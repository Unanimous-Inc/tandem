// LLVM IR code generator.
//
// The analysed tree is lowered to LLVM IR, which clang -O3 turns into machine
// code. Locals become allocas in the entry block so LLVM's mem2reg promotes
// them to registers; values whose static type is `number` are kept as raw
// doubles and only boxed when they meet something dynamic; every call to a
// function the compiler can see is a direct call with arguments in registers.
//
// A program is a set of modules. Each module's top-level code becomes one
// function; `tandem_entry` calls the imported modules' initialisers in
// dependency order and then runs the entry module itself. Module-level
// symbols that are shared across functions or modules live in global cells.

#include "ast.h"
#include "builtins.h"
// The object layouts and string flags, shared with the runtime. A literal's Str
// header is written into the program by this file, so these numbers are
// compiled into every binary that has a string literal in it.
#include "../runtime/layout.h"

// True while generating the wasm32 target: size_t is 32-bit there, so the
// runtime declarations that take a size_t say i32 and the calls pass one.
bool g_wasm_target = false;

// The bound the integer loop guard proves every loop counter and its limit
// inside, wide enough for any real loop length and far from overflow.
#define INT_LOOP_SAFE 1073741824LL /* 2^30 */
// Field slots named to the optimiser as non-overlapping (see MK_FIELD).
#define TBAA_FIELDS 256

#define FN_GEN 1
#define FN_ASYNC 2
#define FN_MEM 8

// The member flags of an interface's emitted member table; must match
// IFACE_MEM_* in runtime/tandem.h.
#define IFACE_MEM_OPTIONAL 1
#define IFACE_MEM_METHOD 2

// The runtime's object tags and layouts come from runtime/layout.h, the same
// file the runtime reads.
#define TAG_FN T_FN
#define TAG_INST T_INST
#define OFF_FN_FLAGS 12
#define OFF_FN_CODE 16

enum { REP_I64, REP_DOUBLE, REP_INT };

typedef struct {
    char *reg;
    int rep;
} Val;

enum { ST_ALLOCA, ST_CELL, ST_GLOBAL };

// One try/finally being emitted. Exits inside the try record why they are
// leaving in `reason` (0 normal, 2 return, 3 break, 4 continue) and jump to
// the finally block, which runs it and then resumes the exit.
typedef struct {
    char *label;
    char *reason; // alloca i32
    char *saved;  // alloca i64: the exception parked while the finalizer runs
    char *had;    // alloca i32: whether an exception was parked
    int breakDepth;
    int continueDepth;
    char *breakTarget;
    char *continueTarget;
} FnFinally;

typedef struct {
    int kind;
    char *ptr; // alloca holding the value, or the holder of a boxed cell
    int ty;    // representation of the value in an alloca
} Storage;

typedef struct {
    Buf lines;
    Buf allocas;
    int n;
    int labelCount;
    int scratchCount;
    Ty *arrayHint; // the declared type of the array literal being built
    bool terminated;
    char *current; // label of the block being emitted, for phi nodes
    char *entryBlock;
    StrVec breakLabels;
    StrVec continueLabels;
    StrVec loopNames;     // per break target: the label, or "" when it has none
    StrVec contNames;     // per continue target: the label, or ""
    char *pendingLabel; // a label waiting for the loop it names
    StrVec catchLabels; // innermost handler last
    char *unwindLabel;  // lazily created: an exception leaves the function
    bool framePushed;   // this function pushed a trace frame
    char *frameSlot;    // its alloca, which `pop` hands back
    int frameCount;     // names the alloca
    FnFinally *finallies;
    int nfinallies;
    int capFinallies;
    char *retvalSlot; // the return value in flight through try/finally
    IntMap storages;
    FnNode *fn;
    char *name;
    // Optional-chaining short-circuit targets (innermost last).
    char *chainEnds[32];
    char *chainSlots[32];
    int chainDepth;
    // Indices this loop nest has proved in range for one array: the loop
    // variable is at least `lo` and below `arr.length`, and nothing in the
    // body can change either. See index_fact_push.
    struct {
        Sym *var;
        Sym *arr;
        long lo;
    } facts[8];
    int nfacts;
    // The header of an array the enclosing loop cannot change: the untagged
    // Arr*, its length as an i32 and as a double, and its data pointer, loaded
    // once in the loop's preheader and reused by every subscript in the body.
    // See hoist_array_headers.
    struct {
        Sym *sym;
        char *len;   // i32
        char *len_d; // the same length as a double
        char *data;  // Value *
        long minoff; // lowest subscript offset from the loop counter
        long maxoff; // highest
        int hits;    // how many subscripts of it the body has
        bool shaped; // every subscript of it in the body is `counter + offset`
    } headers[4];
    int nheaders;
    // A string whose length the loop cannot change: its code-point count as a
    // double, loaded once in the preheader so `s.length` in the condition and
    // the body is a slot read instead of a runtime call. See
    // hoist_string_lengths.
    struct {
        Sym *sym;
        char *len_d;
    } strlens[4];
    int nstrlens;
    // A string the loop subscripts and cannot change: its untagged pointer, its
    // length as an i32 and as a double, the address of its first byte, and
    // whether it is ASCII -- all loaded once in the preheader so an
    // `a[i] === b[j]` cell pays for the index and the byte, not for four header
    // loads and two flag tests. See hoist_string_headers.
    struct {
        Sym *sym;
        char *ptr;   // ptr to the Str
        char *len;   // i32
        char *len_d; // double
        char *data;  // ptr to the first byte
        char *ascii; // i1
    } strheads[4];
    int nstrheads;
    // The same for a string *literal* the loop subscripts. A literal has no
    // binding to prove anything about: the bytes are the program's own, so the
    // header is the preheader's by construction. Without this the cell loads the
    // length, the flag and the data address on every iteration, because the
    // loads go through an `inttoptr` of a masked value and the optimiser cannot
    // prove the loop's array stores do not alias a constant address.
    struct {
        Node *lit;
        char *ptr;     // ptr to the Str
        char *len_d;   // double
        char *data;    // ptr to the first byte
        char *ascii;   // i1
        long known;    // its code-point length, when the bytes say so; -1 otherwise
    } strlits[4];
    int nstrlits;
    // The string subscripts a guard-eligible loop has: the index expression, the
    // string, and the offset from the loop counter when the index is
    // `counter + offset`. Filled by hoist_string_headers and spent by
    // loop_guard, which can then prove the whole loop's domain for a string the
    // same way it proves it for an array.
    struct {
        Node *index;
        Sym *sym;
        long off;
        bool shaped;
        bool invariant;
    } strsubs[8];
    int nstrsubs;
    // The string subscripts this loop's guard proved in range, so the fast copy
    // reads the bytes without testing the domain on every iteration. Popped
    // with the guard, so the slow copy keeps every check.
    Node *strunchecked[4];
    int nstrunchecked;
    // Strings this loop's guard has proved ASCII, so the fast copy reads bytes
    // directly. Popped with the guard, so the slow copy keeps the flag test.
    Sym *strascii[4];
    int nstrascii;
    // String bytes this loop's guard proved readable and that do not change
    // across the loop, loaded once in the fast copy's entry and reused by every
    // comparison in the body.
    struct {
        Node *index;
        char *byte;
    } strbytes[4];
    int nstrbytes;
    // Subscripts the guard has proved in range and whole, whose byte the fast
    // copy loads when it begins. Consumed by the caller right after the guard.
    struct {
        Node *index;
        char *data;
        char *idx_double;
    } pendbytes[4];
    int npendbytes;
    // Arrays whose every subscript this loop proved in range outside the body,
    // so the body reads them unchecked. See loop_guard.
    Sym *unchecked[4];
    int nunchecked;
    // Non-zero while emitting the fast copy of a versioned loop, which is the
    // only place a guard is allowed to be hoisted from: versioning a loop
    // inside a versioned loop would double the body again for no gain.
    int versionDepth;
    // Loop counters this nest has proved hold a whole number on every
    // iteration, with the lowest value each can take: they start at a whole
    // value and only ever step by one more. An index built from one needs no
    // integrality test, and a subscript compared against one needs no test at
    // all when the loop's own range is proved. See whole_var_push.
    struct {
        Sym *var;
        long lo;
    } wholes[8];
    int nwholes;
    // A whole loop counter's integer mirror, stepped with the double counter
    // and used for every array subscript built from it. Two conversions per
    // cell and the double offset arithmetic disappear; the double remains the
    // language's value and the loop's own condition still tests it.
    struct {
        Sym *sym;
        char *slot;
        long step;
        int used;
    } shadows[8];
    int nshadows;
    int shadowCount;
    // A guarded loop counter carried as an i64 in the fast copy: the loop's
    // guard proved the counter whole and its limit whole inside the safe range,
    // so the condition, the step and the indices built from it are integer
    // arithmetic instead of double arithmetic with conversions. The language's
    // double binding is written back once at the loop's exit.
    struct {
        Sym *sym;
        char *slot;
    } intvars[8];
    int nintvars;
    int intvarCount;
    Sym *guard_int_sym;
    // The arrays a counted loop's preheader reserved room for: every `push`
    // into them in the body stores straight past the capacity test. See
    // try_push_loop.
    Sym *reserved_syms[8];
    int nreserved;
    // The reserved loop's body is one push of a value already in hand: it
    // cannot call or panic, so its span store and its pending-exception test
    // are dead weight on every iteration.
    bool quiet_body;
    // The builder a counted append loop reserved text for: each iteration
    // stores its literal at the cursor and advances it (see try_builder_loop).
    Sym *builder_sym;
    char *builder_slot;
    int builder_lit_len;
    uint64_t builder_lit_bits;
    // A C-ABI export stub has a C signature instead of the Tandem calling
    // convention: the return type and the named parameter list in LLVM IR.
    const char *cRetType;
    const char *cParams;
} FnEmitter;

typedef struct {
    char *text;
    size_t len;
    char *name;
    // A literal whose byte length differs from its code-point length -- one
    // holding a multi-byte or invalid byte -- is not handed to a program as the
    // const object below. Const data has no capacity word, so the runtime never
    // records a seek on it, and a sweep that reads it by index walked from the
    // nearest end on every character: 5,159 instructions a character against
    // 218 for the identical allocated string. Such a literal is allocated once
    // at start-up into `@strv_<name>` and stays const data only for the append
    // fast path, which reads its bytes and never writes the object.
    bool wide;
} StrConst;

typedef struct {
    char *text;
    char *name;
} MsgConst;

typedef struct {
    char *name;
    char *sig;
} Declare;

typedef struct {
    char *name;
    char *type; // the LLVM type, for the `external` declaration form
    char *linkage; // "constant" or "global"
    char *body; // the initialiser, without the "= <linkage> <type>" prefix
} GlobalDef;

typedef struct {
    Analyzed *a;
    StrConst *strings;
    int nstrings;
    int capStrings;
    int *stringBuckets;
    int stringBucketCap;
    MsgConst *messages;
    int nmessages;
    int capMessages;
    StrMap messageIndex;
    Declare *declares;
    int ndeclares;
    int capDeclares;
    FnEmitter **fns;
    int nfns;
    int capFns;
    int ncallSites; // inline-cache slots handed out so far
    Buf globals;    // field-name tables and other module-level constants
    GlobalDef *gdefs;
    int ngdefs;
    int capGdefs;
    bool hasExceptions; // the program can raise: emit a check after each call
    FnEmitter *entry;   // the tandem_entry emitter, for late root registration
    // A shared build: every emitted symbol is hidden so that two libraries in
    // one process cannot interpose on each other's `t_fn_7`, and the surface
    // below is what is visible instead.
    bool shared;
    DynSurface *surface;
    bool cabi;
    bool cabiRefs;
    CAbiSurface *cabiSurface;
} IRGen;

// ---- small helpers -------------------------------------------------------

static char *u64s(uint64_t v) { return str_fmt("%" PRIu64, v); }

static char *double_lit(double n) {
    uint64_t bits;
    memcpy(&bits, &n, 8);
    return str_fmt("0x%016" PRIX64, bits);
}

// LLVM string constants only understand `\\` and `\xx`; a double quote has
// to be written as \22 or the constant ends early.
static void escape_bytes(Buf *b, const char *s, size_t len) {
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\' || c < 32 || c >= 127)
            buf_printf(b, "\\%02x", c);
        else
            buf_char(b, (char)c);
    }
}

static char *tmp(FnEmitter *f) { return str_fmt("%%t%d", f->n++); }

static char *label(FnEmitter *f, const char *prefix) {
    return str_fmt("%s%d", prefix, f->labelCount++);
}

static void emit(FnEmitter *f, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));

static void emit(FnEmitter *f, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    buf_str(&f->lines, "  ");
    buf_vprintf(&f->lines, fmt, ap);
    buf_char(&f->lines, '\n');
    va_end(ap);
}

static void label_line(FnEmitter *f, const char *name) {
    buf_printf(&f->lines, "%s:\n", name);
    f->terminated = false;
    f->current = arena_strdup(name);
}

static char *alloca_(FnEmitter *f, const char *ty, const char *name) {
    buf_printf(&f->allocas, "  %%%s = alloca %s, align 8\n", name, ty);
    return str_fmt("%%%s", name);
}

static char *scratch(FnEmitter *f, int slots) {
    if (slots < 1) slots = 1;
    return alloca_(f, str_fmt("[%d x i64]", slots),
                   str_fmt("scratch%d", f->scratchCount++));
}

static void br(FnEmitter *f, const char *target) {
    if (f->terminated) return;
    emit(f, "br label %%%s", target);
    f->terminated = true;
}

static void cond_br(FnEmitter *f, const char *cond, const char *then,
                    const char *els) {
    if (f->terminated) return;
    emit(f, "br i1 %s, label %%%s, label %%%s", cond, then, els);
    f->terminated = true;
}

// Whether the shadow frame is written inline in generated code. On by default;
// TANDEM_IR_FRAMES=0 restores the two runtime calls, which is the arm this unit
// was measured against and the one to bisect with if a trace regresses.
static bool ir_frames_off(void) {
    static int cached = -1;
    if (cached < 0) {
        const char *v = getenv("TANDEM_IR_FRAMES");
        cached = (v && *v && strcmp(v, "0") == 0) ? 1 : 0;
    }
    return cached == 1;
}

// The address `off` bytes into a frame slot, which is an [5 x i64] alloca.
static char *field_ptr(FnEmitter *f, const char *slot, int off) {
    char *p = tmp(f);
    emit(f, "%s = getelementptr inbounds i8, ptr %s, i64 %d", p, slot, off);
    return p;
}

static void ret(FnEmitter *f, const char *value) {
    if (f->terminated) return;
    // Every exit runs through here, including the unwind block, so the frame
    // an assertion failure walks stays balanced.
    if (f->framePushed && ir_frames_off()) {
        emit(f, "call void @tandem_frame_pop(ptr %s)", f->frameSlot);
    } else if (f->framePushed) {
        // The anchored check `tandem_frame_pop` carries, written where the pop
        // is: a pop that is not the head means the chain is not this frame's,
        // and it aborts with the runtime's own assertion rather than silently
        // shortening the next trace. Both paths check, and both check behind
        // `assert` -- this tree builds the runtime -O2 with no -DNDEBUG, so the
        // guard is live in every build and costs four instructions.
        char *cprev = field_ptr(f, f->frameSlot, 24);
        char *prev = tmp(f);
        emit(f, "%s = load ptr, ptr %s, align 8", prev, cprev);
        char *head = tmp(f);
        emit(f, "%s = load ptr, ptr @tandem_frame_top, align 8", head);
        char *anchored = tmp(f);
        emit(f, "%s = icmp eq ptr %s, %s", anchored, head, f->frameSlot);
        char *bad = label(f, "frame.mismatch");
        char *ok = label(f, "frame.popped");
        emit(f, "br i1 %s, label %%%s, label %%%s", anchored, ok, bad);
        label_line(f, bad);
        emit(f, "call void @tandem_frame_pop_mismatch(ptr %s)", f->frameSlot);
        br(f, ok);
        label_line(f, ok);
        emit(f, "store ptr %s, ptr @tandem_frame_top, align 8", prev);
    }
    emit(f, "ret i64 %s", value);
    f->terminated = true;
}

static void unreachable_(FnEmitter *f) {
    if (f->terminated) return;
    emit(f, "unreachable");
    f->terminated = true;
}

static char *undef6(void) {
    return str_fmt("i64 %s, i64 %s, i64 %s, i64 %s, i64 %s, i64 %s", u64s(V_UNDEF),
                   u64s(V_UNDEF), u64s(V_UNDEF), u64s(V_UNDEF), u64s(V_UNDEF),
                   u64s(V_UNDEF));
}

// The function that builds a module's namespace object. Every module gets
// one; it caches the object in @ns_<id>, so a cycle of namespace re-exports
// terminates on the partially built object.
static char *call_ns(IRGen *g, FnEmitter *f, Module *m) {
    (void)g;
    char *out = tmp(f);
    emit(f, "%s = call i64 @t_modns_%d(i64 %s, i32 0, %s)", out, m->id, u64s(V_UNDEF),
         undef6());
    return out;
}

static char *module_dir(const char *path) {
    const char *slash = strrchr(path, '/');
    if (!slash) return arena_strdup(".");
    return arena_strndup(path, (size_t)(slash - path));
}

// ---- exceptions ----------------------------------------------------------
//
// An exception is a pending flag plus a value, held in two globals that this
// generated module defines and the runtime refers to. After any call that
// could run Tandem code, the emitted check tests the flag: a pending
// exception branches to the nearest enclosing catch in this function, or
// returns early, so the caller's own check sees it and unwinds the same way.
// Coroutines carry it across stacks; the runtime rejects an async function's
// promise when the exception escapes it (see coro.c).

static void add_global(IRGen *g, const char *name, const char *type,
                       const char *linkage, const char *body);
static void add_external_global_once(IRGen *g, const char *name);

static void declare_exception_globals(IRGen *g) {
    add_global(g, "@tandem_exception_flag", "i32", "global", "0");
    add_global(g, "@tandem_exception_value", "i64", "global", u64s(V_UNDEF));
}

// The statement in flight, which the runtime names when it panics or reports
// an uncaught exception. These are plain i32s, not Values, so they are not
// collector roots.
static void declare(IRGen *g, const char *name, const char *sig);

static void declare_location_globals(IRGen *g) {
    add_global(g, "@tandem_here_line", "i32", "global", "0");
    add_global(g, "@tandem_here_col", "i32", "global", "0");
    add_global(g, "@tandem_here_file", "ptr", "global", "null");
    // The shadow stack's head, written by the inline frame emission below and
    // swapped at a coroutine switch in coro.c.
    add_global(g, "@tandem_frame_top", "ptr", "global", "null");
    declare(g, "tandem_frame_pop_mismatch", "void (ptr)");
    // The span captured when the pending exception was raised. Statements run
    // while it unwinds (a finally body, a defer) overwrite the live location,
    // so the report reads these instead.
    add_global(g, "@tandem_exc_line", "i32", "global", "0");
    add_global(g, "@tandem_exc_col", "i32", "global", "0");
    add_global(g, "@tandem_exc_file", "ptr", "global", "null");
}

// Records the span of a statement before it runs.
static void emit_here(FnEmitter *f, int line, int col) {
    if (line <= 0) return;
    emit(f, "store i32 %d, ptr @tandem_here_line, align 4", line);
    emit(f, "store i32 %d, ptr @tandem_here_col, align 4", col);
}

// The span of the call about to be emitted. Evaluating a call's arguments can
// run another tandem function, whose statements overwrite the live location;
// a builtin that panics has no span of its own, so without this it reports the
// callee's last statement instead of the line the call is written on.
static void emit_call_here(FnEmitter *f, int line, int col) {
    emit_here(f, line, col);
}

// Where a pending exception goes: the innermost catch in this function, or
// the function's unwind block (a plain return).
static const char *exception_target(FnEmitter *f) {
    if (f->catchLabels.len) return f->catchLabels.data[f->catchLabels.len - 1];
    if (!f->unwindLabel) f->unwindLabel = label(f, "unwind");
    return f->unwindLabel;
}

// Branch out if an exception is pending. Leaves a fresh block open otherwise.
static void emit_exception_check(IRGen *g, FnEmitter *f) {
    if (!g->hasExceptions) return;
    char *flag = tmp(f);
    emit(f, "%s = load i32, ptr @tandem_exception_flag, align 4", flag);
    char *pending = tmp(f);
    emit(f, "%s = icmp ne i32 %s, 0", pending, flag);
    char *cont = label(f, "nothrow");
    cond_br(f, pending, exception_target(f), cont);
    label_line(f, cont);
}

// Unconditionally leave through the exception path: used right after a
// `throw`, where the flag is certainly set.
static void emit_unwind(IRGen *g, FnEmitter *f) {
    (void)g;
    br(f, exception_target(f));
}

// ---- module-level constants ----------------------------------------------

static uint32_t hash_bytes(const char *s, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= (unsigned char)s[i];
        h *= 16777619u;
    }
    return h;
}

static int str_const(IRGen *g, const char *text, size_t len) {
    if (!g->stringBucketCap) {
        g->stringBucketCap = 64;
        g->stringBuckets = (int *)calloc((size_t)g->stringBucketCap, sizeof(int));
    }
    if ((g->nstrings + 1) * 2 > g->stringBucketCap) {
        int old_cap = g->stringBucketCap;
        int *old = g->stringBuckets;
        g->stringBucketCap = old_cap * 2;
        g->stringBuckets = (int *)calloc((size_t)g->stringBucketCap, sizeof(int));
        for (int i = 0; i < old_cap; i++) {
            int idx = old[i];
            if (!idx) continue;
            uint32_t h = hash_bytes(g->strings[idx - 1].text, g->strings[idx - 1].len);
            int at = (int)(h & (uint32_t)(g->stringBucketCap - 1));
            while (g->stringBuckets[at]) at = (at + 1) & (g->stringBucketCap - 1);
            g->stringBuckets[at] = idx;
        }
        free(old);
    }
    uint32_t h = hash_bytes(text, len);
    int mask = g->stringBucketCap - 1;
    for (int at = (int)(h & (uint32_t)mask);; at = (at + 1) & mask) {
        int idx = g->stringBuckets[at];
        if (!idx) break;
        StrConst *s = &g->strings[idx - 1];
        if (s->len == len && memcmp(s->text, text, len) == 0) return idx - 1;
    }
    if (g->nstrings == g->capStrings) {
        g->capStrings = g->capStrings ? g->capStrings * 2 : 32;
        g->strings = (StrConst *)realloc(g->strings,
                                         (size_t)g->capStrings * sizeof(StrConst));
    }
    StrConst *s = &g->strings[g->nstrings];
    s->text = arena_strndup(text, len);
    s->len = len;
    s->name = str_fmt(".s%d", g->nstrings);
    {
        // The header's own rule: a literal is ASCII when no byte is 0x80 or
        // above. Not "every byte is a lead byte" -- a lone 0xC3 with no
        // continuation after it has as many code points as bytes and is still
        // not ASCII, and it is exactly the shape whose index read must not walk
        // the string.
        bool ascii = true;
        for (size_t i = 0; i < len; i++)
            if ((unsigned char)text[i] >= 0x80) { ascii = false; break; }
        s->wide = !ascii;
    }
    g->nstrings++;
    int at = (int)(h & (uint32_t)mask);
    while (g->stringBuckets[at]) at = (at + 1) & mask;
    g->stringBuckets[at] = g->nstrings;
    return g->nstrings - 1;
}

static char *msg_const(IRGen *g, const char *text) {
    int hit = strmap_get(&g->messageIndex, text);
    if (hit >= 0) return g->messages[hit].name;
    if (g->nmessages == g->capMessages) {
        g->capMessages = g->capMessages ? g->capMessages * 2 : 32;
        g->messages = (MsgConst *)realloc(g->messages,
                                          (size_t)g->capMessages * sizeof(MsgConst));
    }
    g->messages[g->nmessages].text = arena_strdup(text);
    g->messages[g->nmessages].name = str_fmt(".m%d", g->nmessages);
    strmap_put(&g->messageIndex, text, g->nmessages);
    return g->messages[g->nmessages++].name;
}

// `sig` reads "ret (params)"; declarations come out as "declare ret @name(params)".
static void declare(IRGen *g, const char *name, const char *sig) {
    for (int i = 0; i < g->ndeclares; i++) {
        if (strcmp(g->declares[i].name, name) == 0) return;
    }
    if (g->ndeclares == g->capDeclares) {
        g->capDeclares = g->capDeclares ? g->capDeclares * 2 : 32;
        g->declares = (Declare *)realloc(g->declares,
                                         (size_t)g->capDeclares * sizeof(Declare));
    }
    g->declares[g->ndeclares].name = arena_strdup(name);
    g->declares[g->ndeclares].sig = arena_strdup(sig);
    g->ndeclares++;
}

// The immediate encoding of a short string, matching runtime/layout.h.
static uint64_t sstr_bits(const char *text, size_t len) {
    uint64_t w = 0;
    if (len <= 5) {
        if (len) memcpy(&w, text, len);
        bool ascii = true;
        for (size_t i = 0; i < len; i++)
            if ((unsigned char)text[i] & 0x80) ascii = false;
        return ((uint64_t)SSTR_TAG << 48) | (w & SSTR_FIVE_MASK) |
               ((uint64_t)len << SSTR_LEN_SHIFT) | (ascii ? SSTR_ASCII_BIT : 0);
    }
    memcpy(&w, text, 6);
    return ((uint64_t)SSTR_TAG6 << 48) | (w & MASK48);
}

static char *string_value(IRGen *g, FnEmitter *f, const char *text, size_t len) {
    if (len <= SSTR_MAX) return u64s(sstr_bits(text, len));
    // str_const may move the table, so index it only after it has run.
    int index = str_const(g, text, len);
    char *name = g->strings[index].name;
    if (g->strings[index].wide) {
        // The allocated copy, made once at start-up: a const object cannot
        // carry a seek, and every index read of a wide one walked the string.
        char *p = tmp(f);
        emit(f, "%s = load i64, ptr @strv_%s, align 8", p, name);
        char *v = tmp(f);
        emit(f, "%s = or i64 %s, %s", v, p, u64s(TAG_PTR));
        return v;
    }
    char *p = tmp(f);
    emit(f, "%s = ptrtoint ptr @%s to i64", p, name);
    char *v = tmp(f);
    emit(f, "%s = or i64 %s, %s", v, p, u64s(TAG_PTR));
    return v;
}

// ---- forward declarations ------------------------------------------------

static void emit_function(IRGen *g, FnNode *fn, const char *name);
static Val emit_expr(IRGen *g, FnEmitter *f, Node *e);
static char *select_double(FnEmitter *f, char *cond, char *a, char *b);
static void emit_store(IRGen *g, FnEmitter *f, Node *target, Val value, int line,
                       int col);
static const char *int_cmp_pred(BinOp op, bool *ordered);
static bool cmp_operand_node(Node *e);
static bool same_number_node(Node *a, Node *b);

static char *box(FnEmitter *f, Val v);

// A builtin function is one direct call into the runtime, with the arguments
// passed as Values and the unused slots undefined. `RegExp(p, f)` and
// `new RegExp(p, f)` both come through here: the constructor returns its own
// object, so the `new` form is the same call.
static Val emit_builtin_call(IRGen *g, FnEmitter *f, Node *e, int builtinId,
                             NodeVec *args) {
    static const char *const NAMES[] = {"print", "println", "delay", "assert",
                                        "number", "string", "boolean",
                                        "parseint", "parsefloat",
                                        "fromcharcode", "fromcodepoint",
                                        "isinteger", "isfinite", "isnan", "issafeinteger",
                                        "settimeout", "setinterval",
                                        "cleartimeout", "clearinterval",
                                        "encodeuri", "encodeuricomponent",
                                        "decodeuri", "decodeuricomponent",
                                        "structuredclone", "stringraw", "regexp",
                                        "regexpescape", "cstr", "cstrfree",
                                        "cstrtext"};
    // Indexed by builtin id, so a new id in compiler/builtins.h needs its
    // name here or the call names a symbol that does not exist.
    const char *fn_name = str_fmt("tandem_b_%s", NAMES[builtinId - 1]);
    declare(g, fn_name, "i64 (i64, i32, i64, i64, i64, i64, i64, i64)");
    char *vals[6];
    for (int i = 0; i < args->len; i++) {
        Val v = emit_expr(g, f, args->data[i]);
        vals[i] = box(f, v);
    }
    for (int i = args->len; i < 6; i++) vals[i] = u64s(V_UNDEF);
    Buf joined;
    buf_init(&joined);
    for (int i = 0; i < 6; i++) {
        if (i) buf_str(&joined, ", ");
        buf_printf(&joined, "i64 %s", vals[i]);
    }
    char *v = tmp(f);
    emit_call_here(f, e->line, e->col);
    emit(f, "%s = call i64 @%s(i64 %s, i32 %d, %s)", v, fn_name, u64s(V_UNDEF),
         args->len, joined.data);
    free(joined.data);
    Val out = {v, REP_I64};
    return out;
}

static void emit_chain_check(FnEmitter *f, const char *boxed);
static void emit_stmt(IRGen *g, FnEmitter *f, Node *st);
static void emit_stmts(IRGen *g, FnEmitter *f, NodeVec *body);
// Defined with the index analysis below; the loop emitter needs it.
static void index_fact_push(IRGen *g, FnEmitter *f, Node *loop);
static void hoist_array_headers(IRGen *g, FnEmitter *f, Node *body, Sym *var);
static void hoist_string_lengths(IRGen *g, FnEmitter *f, Node *loop);
static bool str_head_lookup(FnEmitter *f, Sym *sym, int *at);
static bool array_unchecked(FnEmitter *f, Sym *sym);
static void scan_fact(Node *n, Sym *var, Sym *arr, unsigned *flags);
static void whole_var_push(FnEmitter *f, Node *loop);
static void shadow_var_push(IRGen *g, FnEmitter *f, Node *loop);
static bool shadow_index(FnEmitter *f, Node *e, char **out);
static void shadow_step(IRGen *g, FnEmitter *f, Sym *sym);
static bool index_offset(Node *index, Sym *var, long *off);
static char *loop_guard(IRGen *g, FnEmitter *f, Node *st, int headers_from,
                        int strsubs_from);
static void emit_for_body(IRGen *g, FnEmitter *f, Node *st, Sym *loop_sym, char *exit);
static void hoist_string_headers(IRGen *g, FnEmitter *f, Node *st);
static bool str_lit_lookup(FnEmitter *f, Node *lit, char **len_d, char **data,
                           char **ascii, long *known);
static bool is_string_index(Node *e);
static bool index_is_whole(FnEmitter *f, Node *e);
static void emit_try(IRGen *g, FnEmitter *f, Node *st);
static char *emit_check(IRGen *g, FnEmitter *f, Node *e, char *boxed);
static char *emit_cond(IRGen *g, FnEmitter *f, Node *e);
static char *to_cond(IRGen *g, FnEmitter *f, Node *e, Val v);
static Val emit_update(IRGen *g, FnEmitter *f, Node *target, UnOp op, bool postfix,
                       int line, int col);

// ---- storage -------------------------------------------------------------

static char *ptr_of(FnEmitter *f, const char *boxed) {
    char *masked = tmp(f);
    emit(f, "%s = and i64 %s, %s", masked, boxed, u64s(MASK48));
    return masked;
}

static char *as_ptr(FnEmitter *f, const char *boxed) {
    char *p = tmp(f);
    emit(f, "%s = inttoptr i64 %s to ptr", p, ptr_of(f, boxed));
    return p;
}

static void declare_storage(IRGen *g, FnEmitter *f, Sym *sym) {
    if (imap_get(&f->storages, sym->id)) return;
    Storage *st = (Storage *)arena_alloc(sizeof(Storage));
    if (sym->needsGlobal) {
        st->kind = ST_GLOBAL;
        st->ptr = str_fmt("@cell_%d", sym->id);
        st->ty = REP_I64;
    } else if (sym->captured) {
        char *holder = alloca_(f, "i64", str_fmt("cell%d", sym->id));
        declare(g, "tandem_cell_new", "i64 (i64)");
        char *cell = tmp(f);
        emit(f, "%s = call i64 @tandem_cell_new(i64 %s)", cell, u64s(V_UNDEF));
        emit(f, "store i64 %s, ptr %s, align 8", cell, holder);
        st->kind = ST_CELL;
        st->ptr = holder;
        st->ty = REP_I64;
    } else {
        st->kind = ST_ALLOCA;
        st->ty = sym->ty && sym->ty->k == TY_NUMBER ? REP_DOUBLE : REP_I64;
        st->ptr = alloca_(f, st->ty == REP_DOUBLE ? "double" : "i64",
                          str_fmt("v%d", sym->id));
    }
    imap_put(&f->storages, sym->id, st);
}

static char *cell_ptr(FnEmitter *f, Storage *st) {
    char *boxed = tmp(f);
    emit(f, "%s = load i64, ptr %s, align 8", boxed, st->ptr);
    return as_ptr(f, boxed);
}

// tandem_iter_done reads one field of the iterator, so emit the load inline
// rather than calling out for it on every iteration.
static char *emit_iter_done(FnEmitter *f, const char *state) {
    char *p = as_ptr(f, state);
    char *slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 12", slot, p);
    char *v = tmp(f);
    emit(f, "%s = load i32, ptr %s, align 4", v, slot);
    char *out = tmp(f);
    emit(f, "%s = icmp ne i32 %s, 0", out, v);
    return out;
}

// ---- amortised string appending ------------------------------------------
//
// `s = s + e` and `s += e` on a local string variable become a call to
// tandem_str_append, which grows the buffer in place when nothing else refers
// to it. That is only sound because the owned flag means "this variable is the
// only reference", so every other read of such a variable clears the flag
// first: after a freeze, an append has to allocate a fresh buffer.
//
// Clearing the flag is three instructions on the string header, so it is
// emitted inline rather than called.

static bool is_string_expr(Node *n) { return n && n->t && n->t->k == TY_STRING; }

// ---- the inlined append --------------------------------------------------
//
// `s = s + "x"` on an append-mode variable is the commonest append in a program,
// and the whole of it went through `tandem_str_append`: a call, two header loads
// the callee redoes, a byte scan to learn that a literal is ASCII, and a return.
// The literal's length and ASCII-ness are known here, and a literal cannot alias
// the buffer being written, so the common case can be written inline.
//
// The rule the call enforces is not relaxed: this runs only when the slot holds a
// string, its owned flag is set, and it has room. Every other shape -- a number,
// an expression, `s += s`, a literal longer than the copy below, a slot that is a
// cell rather than a local -- takes the same call it took before.

// The bytes of a string literal that can be written with one inline copy, or
// false for anything else. ASCII only: a non-ASCII literal would need the code
// point count and would clear STR_ASCII, and neither is worth guessing here.
static bool inline_append_bytes(Node *rhs, size_t *len) {
    if (!rhs || rhs->kind != N_STR || !rhs->as.str.value) return false;
    size_t n = rhs->as.str.len;
    if (n == 0 || n > 32) return false;
    for (size_t i = 0; i < n; i++)
        if ((unsigned char)rhs->as.str.value[i] >= 0x80) return false;
    *len = n;
    return true;
}

// Emits the inline append and returns the value it leaves in the slot. The slow
// arm is the existing call, so a case this does not recognise is exactly the old
// code path, in place.
static char *emit_inline_literal_append(IRGen *g, FnEmitter *f, Storage *st,
                                        Node *rhs, size_t litlen) {
    const unsigned long long kPtrTag = 0x7FFAULL;
    const unsigned long long kMask48 = 0x0000FFFFFFFFFFFFULL;
    const int kStrTag = 1;  // T_STR
    char *v = tmp(f);
    emit(f, "%s = load i64, ptr %s, align 8", v, st->ptr);
    // The pointer test comes first, and the header is read only inside the arm
    // that passed it. A tagged immediate is a small integer and a boxed double is
    // a mid-range one; `inttoptr` either of those and loading the object tag
    // faults on exactly the values this guard exists to reject.
    char *tag = tmp(f);
    emit(f, "%s = lshr i64 %s, 48", tag, v);
    char *isptr = tmp(f);
    emit(f, "%s = icmp eq i64 %s, %llu", isptr, tag, kPtrTag);
    char *isobj = label(f, "append_isobj");
    char *fast = label(f, "append_fast");
    char *slow = label(f, "append_slow");
    char *done = label(f, "append_done");
    cond_br(f, isptr, isobj, slow);

    label_line(f, isobj);
    char *payload = tmp(f);
    emit(f, "%s = and i64 %s, %llu", payload, v, kMask48);
    char *obj = tmp(f);
    emit(f, "%s = inttoptr i64 %s to ptr", obj, payload);
    char *otag = tmp(f);
    emit(f, "%s = load i32, ptr %s, align 4", otag, obj);
    char *isstr = tmp(f);
    emit(f, "%s = icmp eq i32 %s, %d", isstr, otag, kStrTag);
    char *lenptr = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", lenptr, obj, OFF_STR_LEN);
    char *len = tmp(f);
    emit(f, "%s = load i32, ptr %s, align 4", len, lenptr);
    char *capptr = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", capptr, obj, OFF_STR_CAP);
    char *cap = tmp(f);
    emit(f, "%s = load i32, ptr %s, align 4", cap, capptr);
    char *owns = tmp(f);
    emit(f, "%s = and i32 %s, %u", owns, cap, (unsigned)STR_OWNED);
    char *owned = tmp(f);
    emit(f, "%s = icmp ne i32 %s, 0", owned, owns);
    char *room = tmp(f);
    emit(f, "%s = and i32 %s, %u", room, cap,
         (unsigned)(~(unsigned)(STR_OWNED | STR_ASCII)));
    char *need = tmp(f);
    emit(f, "%s = add i32 %s, %u", need, len, (unsigned)litlen);
    char *fits = tmp(f);
    emit(f, "%s = icmp ule i32 %s, %s", fits, need, room);
    char *a = tmp(f);
    emit(f, "%s = and i1 %s, %s", a, isstr, owned);
    char *ok = tmp(f);
    emit(f, "%s = and i1 %s, %s", ok, a, fits);
    cond_br(f, ok, fast, slow);

    label_line(f, slow);
    declare(g, "tandem_str_append", "i64 (ptr, i64)");
    char *rhs_v = string_value(g, f, rhs->as.str.value, rhs->as.str.len);
    char *res = tmp(f);
    emit(f, "%s = call i64 @tandem_str_append(ptr %s, i64 %s)", res, st->ptr,
         rhs_v);
    br(f, done);

    label_line(f, fast);
    // The bytes: a constant-size copy out of the literal the compiler already
    // emitted, so no length is computed at run time and its Value is never
    // materialised. The literal cannot alias the buffer, which is the whole
    // reason this shape is safe to write into.
    char *data = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", data, obj, OFF_STR_DATA);
    char *len64 = tmp(f);
    emit(f, "%s = zext i32 %s to i64", len64, len);
    char *dp = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %s", dp, data, len64);
    int lit_index = str_const(g, rhs->as.str.value, rhs->as.str.len);
    char *litdata = tmp(f);
    emit(f, "%s = getelementptr i8, ptr @%s, i64 %d", litdata,
         g->strings[lit_index].name, OFF_STR_DATA);
    declare(g, "llvm.memcpy.p0.p0.i64", "void (ptr, ptr, i64, i1)");
    emit(f, "call void @llvm.memcpy.p0.p0.i64(ptr %s, ptr %s, i64 %u, i1 false)",
         dp, litdata, (unsigned)litlen);
    // The terminator, the length, and the code-point count. An ASCII literal
    // adds one code point per byte and cannot clear STR_ASCII, so the count is
    // extended when it is known and left unknown when it is not.
    emit(f, "store i32 %s, ptr %s, align 4", need, lenptr);
    char *endp = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %u", endp, dp, (unsigned)litlen);
    emit(f, "store i8 0, ptr %s, align 1", endp);
    char *cplenptr = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", cplenptr, obj, OFF_STR_CPLEN);
    char *cplen = tmp(f);
    emit(f, "%s = load i32, ptr %s, align 4", cplen, cplenptr);
    char *known = tmp(f);
    emit(f, "%s = icmp ne i32 %s, -1", known, cplen);
    char *inc = tmp(f);
    emit(f, "%s = add i32 %s, %u", inc, cplen, (unsigned)litlen);
    char *newcp = tmp(f);
    emit(f, "%s = select i1 %s, i32 %s, i32 -1", newcp, known, inc);
    emit(f, "store i32 %s, ptr %s, align 4", newcp, cplenptr);
    br(f, done);

    label_line(f, done);
    char *out = tmp(f);
    emit(f, "%s = phi i64 [ %s, %%%s ], [ %s, %%%s ]", out, res, slow, v, fast);
    return out;
}

// A symbol may be appended to in place when it provably holds a string at
// every point it is appended to. That holds when it is declared with a string
// initialiser and every other write to it is either another self-append or a
// string-typed expression: a self-append on a string concatenates, because
// tandem_add concatenates as soon as one operand is a string, so the invariant
// is preserved. Any other write leaves it unproven and disables the
// optimisation for that symbol.
//
// The `s` in a loop that builds a string is exactly this shape. Note that the
// analyser's own type for such a variable is usually not `string`, because it
// cannot decide what `string + number` produces; that is why this pass exists.

static void mark_string_appends(Node *n, bool value_used);

static void mark_string_appends_vec(NodeVec *v) {
    for (int i = 0; i < v->len; i++) mark_string_appends(v->data[i], true);
}

// The elements of a block are statements, so a self-append at the top of one
// has its result discarded and can grow its buffer in place.
static void mark_string_appends_stmts(NodeVec *v) {
    for (int i = 0; i < v->len; i++) mark_string_appends(v->data[i], false);
}

// True for `target = target + value`, which is also how the analyser has
// already rewritten `target += value`.
static bool is_self_append(Node *assign) {
    if (assign->kind != N_ASSIGN) return false;
    Node *target = assign->as.assign.target;
    Node *value = assign->as.assign.value;
    if (target->kind != N_NAME || !target->as.name.sym) return false;
    if (value->kind != N_BINARY || value->as.binary.op != OP_ADD) return false;
    Node *left = value->as.binary.left;
    return left->kind == N_NAME && left->as.name.sym == target->as.name.sym;
}

static void mark_string_appends(Node *n, bool value_used) {
    if (!n) return;
    if (n->kind == N_DECL && n->as.decl.sym && is_string_expr(n->as.decl.init))
        n->as.decl.sym->strAppendInit = true;
    if (n->kind == N_ASSIGN && n->as.assign.target->kind == N_NAME &&
        n->as.assign.target->as.name.sym) {
        Sym *sym = n->as.assign.target->as.name.sym;
        if (is_self_append(n)) {
            // `s = s + e` used as a value hands the same buffer to whatever
            // reads the result, and growing it later would change that too.
            if (value_used) sym->strAppendOk = false;
            else sym->strAppendSeen = true;
        } else if (!is_string_expr(n->as.assign.value)) {
            sym->strAppendOk = false;
        }
    }
    switch (n->kind) {
        case N_BLOCK:
        case N_ARRAY:
            mark_string_appends_stmts(&n->as.block.items);
            break;
        case N_EXPR_STMT: mark_string_appends(n->as.exprStmt.expr, false); break;
        case N_DECL: mark_string_appends(n->as.decl.init, true); break;
        case N_IF:
            mark_string_appends(n->as.ifs.cond, true);
            mark_string_appends(n->as.ifs.then, false);
            mark_string_appends(n->as.ifs.els, false);
            break;
        case N_WHILE:
            mark_string_appends(n->as.whileLoop.cond, true);
            mark_string_appends(n->as.whileLoop.body, false);
            break;
        case N_DO_WHILE:
            mark_string_appends(n->as.doWhile.body, false);
            mark_string_appends(n->as.doWhile.cond, true);
            break;
        case N_FOR:
            mark_string_appends(n->as.forLoop.init, false);
            mark_string_appends(n->as.forLoop.cond, true);
            mark_string_appends(n->as.forLoop.update, false);
            mark_string_appends(n->as.forLoop.body, false);
            break;
        case N_FOR_OF:
            mark_string_appends(n->as.forOf.iter, true);
            mark_string_appends(n->as.forOf.body, false);
            break;
        case N_SWITCH:
            mark_string_appends(n->as.switchStmt.disc, true);
            for (int i = 0; i < n->as.switchStmt.cases.len; i++) {
                Node *clause = n->as.switchStmt.cases.data[i];
                mark_string_appends(clause->as.caseClause.test, true);
                for (int k = 0; k < clause->as.caseClause.body.len; k++)
                    mark_string_appends(clause->as.caseClause.body.data[k], false);
            }
            break;
        case N_RETURN: mark_string_appends(n->as.ret.arg, true); break;
        case N_THROW: mark_string_appends(n->as.throwStmt.arg, true); break;
        case N_DEFER: mark_string_appends(n->as.deferStmt.body, false); break;
        case N_TRY:
            mark_string_appends(n->as.tryStmt.body, false);
            mark_string_appends(n->as.tryStmt.handler, false);
            mark_string_appends(n->as.tryStmt.finalizer, false);
            break;
        case N_BINARY:
            mark_string_appends(n->as.binary.left, true);
            mark_string_appends(n->as.binary.right, true);
            break;
        case N_LOGICAL:
            mark_string_appends(n->as.logical.left, true);
            mark_string_appends(n->as.logical.right, true);
            break;
        case N_UNARY: mark_string_appends(n->as.unary.arg, true); break;
        case N_POSTFIX: mark_string_appends(n->as.postfix.arg, true); break;
        case N_TERNARY:
            mark_string_appends(n->as.ternary.cond, true);
            mark_string_appends(n->as.ternary.then, true);
            mark_string_appends(n->as.ternary.els, true);
            break;
        case N_ASSIGN:
            mark_string_appends(n->as.assign.target, true);
            mark_string_appends(n->as.assign.value, true);
            break;
        case N_CALL:
            mark_string_appends(n->as.call.callee, true);
            mark_string_appends_vec(&n->as.call.args);
            break;
        case N_MEMBER: mark_string_appends(n->as.member.object, true); break;
        case N_INDEX:
            mark_string_appends(n->as.index.object, true);
            mark_string_appends(n->as.index.index, true);
            break;
        case N_SPREAD: mark_string_appends(n->as.spread.arg, true); break;
        case N_BORROW: mark_string_appends(n->as.borrow.expr, true); break;
        case N_OPT_CHAIN: mark_string_appends(n->as.optChain.expr, true); break;
        case N_AS: mark_string_appends(n->as.asExpr.expr, true); break;
        case N_IMPORT_EXPR: mark_string_appends(n->as.importExpr.spec, true); break;
        case N_TEMPLATE: mark_string_appends_vec(&n->as.templateLit.parts); break;
        case N_OBJECT: mark_string_appends_vec(&n->as.objectLit.values); break;
        case N_NEW: mark_string_appends_vec(&n->as.newExpr.args); break;
        case N_SUPER_CALL: mark_string_appends_vec(&n->as.superCall.args); break;
        case N_AWAIT: mark_string_appends(n->as.awaitExpr.arg, true); break;
        case N_YIELD: mark_string_appends(n->as.yieldExpr.arg, true); break;
        case N_CHECK: mark_string_appends(n->as.check.expr, true); break;
        case N_INSTANCEOF:
            mark_string_appends(n->as.instanceOf.value, true);
            mark_string_appends(n->as.instanceOf.clsExpr, true);
            break;
        case N_FN: mark_string_appends(n->as.fnExpr.fn->body, false); break;
        case N_FN_DECL: mark_string_appends(n->as.fnDecl.fn->body, false); break;
        case N_CLASS_DECL: {
            ClassDecl *cls = n->as.classDecl.cls;
            for (int i = 0; i < cls->fields.len; i++)
                mark_string_appends(cls->fields.data[i]->init, true);
            for (int i = 0; i < cls->statics.len; i++)
                mark_string_appends(cls->statics.data[i]->init, true);
            for (int i = 0; i < cls->methods.len; i++)
                mark_string_appends(cls->methods.data[i]->body, false);
            if (cls->ctor) mark_string_appends(cls->ctor->body, false);
            break;
        }
        default: break;
    }
}

// Marks every symbol in the program that some `s = s + e` assigns to, so that
// reads of it freeze the buffer first. Runs before any code is emitted.
static void mark_program_string_appends(Analyzed *a) {
    Program *prog = a->prog;
    for (int i = 0; i < a->syms.len; i++) {
        Sym *s = a->syms.data[i];
        s->strAppendSeen = false;
        s->strAppendOk = true;
        s->strAppendInit = false;
    }
    for (int i = 0; i < prog->modules.len; i++) {
        Module *m = prog->modules.data[i];
        for (int j = 0; j < m->body.len; j++) mark_string_appends(m->body.data[j], false);
    }
    for (int i = 0; i < a->syms.len; i++) {
        Sym *s = a->syms.data[i];
        // Only a variable that lives in a stack slot of one function can be
        // proven unshared: a captured variable is reachable from a closure and
        // a global cell from every module.
        s->strAppend = s->strAppendSeen && s->strAppendOk && s->strAppendInit &&
                       !s->captured && !s->needsGlobal;
    }
}

static void freeze_owned_string(FnEmitter *f, const char *boxed) {
    // A short string lives in the value and has no capacity word; the tag test
    // keeps the header load off its payload.
    char *hi = tmp(f);
    emit(f, "%s = lshr i64 %s, 48", hi, boxed);
    char *isptr = tmp(f);
    emit(f, "%s = icmp eq i64 %s, %s", isptr, hi, u64s(0x7FFAULL));
    char *done0 = label(f, "nofreeze");
    char *heap = label(f, "freezeptr");
    cond_br(f, isptr, heap, done0);
    label_line(f, heap);
    char *p = as_ptr(f, boxed);
    char *capPtr = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 12", capPtr, p);
    char *cap = tmp(f);
    emit(f, "%s = load i32, ptr %s, align 4", cap, capPtr);
    // String literals live in read-only memory and are never owned, so the
    // store must happen only when the flag is set.
    char *owned = tmp(f);
    emit(f, "%s = and i32 %s, %u", owned, cap, STR_OWNED);
    char *has = tmp(f);
    emit(f, "%s = icmp ne i32 %s, 0", has, owned);
    char *freeze = label(f, "freeze");
    char *done = label(f, "nofreeze");
    cond_br(f, has, freeze, done);
    label_line(f, freeze);
    char *frozen = tmp(f);
    emit(f, "%s = and i32 %s, %d", frozen, cap, (int)~STR_OWNED);
    emit(f, "store i32 %s, ptr %s, align 4", frozen, capPtr);
    br(f, done);
    label_line(f, done);
    char *merged = label(f, "nofreezeend");
    br(f, merged);
    label_line(f, done0);
    br(f, merged);
    label_line(f, merged);
}

// `may_capture` is false only where the caller has proved that the value never
// reaches a callee that could store it: then an append-mode string keeps its
// owned flag and the next append grows in place. It defaults to true everywhere
// else, because a wrong "cannot capture" is a use-after-free and a wrong
// "captures" is only a copy.
static int int_var_find(FnEmitter *f, Sym *sym);

static Val read_sym_maybe(IRGen *g, FnEmitter *f, Sym *sym, bool may_capture) {
    // A native class's object is made at start-up by the runtime, so the
    // symbol reads that global instead of a cell generated code fills in.
    if (sym->kind == SYM_CLASS && sym->cls && sym->cls->isNative) {
        add_external_global_once(g, str_fmt("@%s", sym->cls->nativeGlobal));
        char *v = tmp(f);
        emit(f, "%s = load i64, ptr @%s, align 8", v, sym->cls->nativeGlobal);
        Val out = {v, REP_I64};
        return out;
    }
    Storage *st = (Storage *)imap_get(&f->storages, sym->id);
    if (!st) {
        declare_storage(g, f, sym);
        st = (Storage *)imap_get(&f->storages, sym->id);
    }
    int iv = int_var_find(f, sym);
    if (iv >= 0) {
        char *v = tmp(f);
        emit(f, "%s = load i64, ptr %s, align 8", v, f->intvars[iv].slot);
        Val out = {v, REP_INT};
        return out;
    }
    if (st->kind == ST_ALLOCA) {
        char *v = tmp(f);
        emit(f, "%s = load %s, ptr %s, align 8", v,
             st->ty == REP_DOUBLE ? "double" : "i64", st->ptr);
        if (sym->strAppend && may_capture) freeze_owned_string(f, v);
        Val out = {v, st->ty};
        return out;
    }
    char *cp = cell_ptr(f, st);
    char *slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", slot, cp, OFF_CELL_VALUE);
    char *v = tmp(f);
    emit(f, "%s = load i64, ptr %s, align 8", v, slot);
    Val out = {v, REP_I64};
    return out;
}

static char *box(FnEmitter *f, Val v);
static char *unbox(IRGen *g, FnEmitter *f, Val v, Ty *ty, int line, int col);
static int int_var_find(FnEmitter *f, Sym *sym);
static void push_loop(FnEmitter *f, char *exit, char *cont);
static void pop_loop(FnEmitter *f);
static int labelled_loop(FnEmitter *f, const char *name, bool cont);

static Val read_sym(IRGen *g, FnEmitter *f, Sym *sym) {
    return read_sym_maybe(g, f, sym, true);
}

// An exported `let` is a live binding. Its namespace object, once built, has
// to see every later write, including writes made from another module.
static void emit_ns_updates(IRGen *g, FnEmitter *f, Sym *sym, const char *value) {
    if (!sym->needsGlobal || !sym->scope || sym->scope->kind != SCOPE_MODULE) return;
    Program *prog = g->a->prog;
    for (int i = 0; i < prog->modules.len; i++) {
        Module *m = prog->modules.data[i];
        for (int j = 0; j < m->nsExports.len; j++) {
            ExportEntry *entry = &m->nsExports.data[j];
            if (entry->sym != sym) continue;
            char *cached = tmp(f);
            emit(f, "%s = load i64, ptr @ns_%d, align 8", cached, m->id);
            char *is_null = tmp(f);
            emit(f, "%s = icmp eq i64 %s, 0", is_null, cached);
            char *update = label(f, "nsupdate");
            char *skip = label(f, "nsskip");
            cond_br(f, is_null, skip, update);
            label_line(f, update);
            declare(g, "tandem_objmap_set", "void (i64, ptr, i64)");
            emit(f, "call void @tandem_objmap_set(i64 %s, ptr @%s, i64 %s)", cached,
                 msg_const(g, entry->name), value);
            br(f, skip);
            label_line(f, skip);
        }
    }
}

static void store_sym(IRGen *g, FnEmitter *f, Sym *sym, Val value, int line, int col) {
    Storage *st = (Storage *)imap_get(&f->storages, sym->id);
    if (!st) {
        declare_storage(g, f, sym);
        st = (Storage *)imap_get(&f->storages, sym->id);
    }
    int iv = int_var_find(f, sym);
    if (iv >= 0) {
        char *i64 = value.rep == REP_INT ? value.reg : NULL;
        if (!i64) {
            char *d = unbox(g, f, value, sym->ty, line, col);
            i64 = tmp(f);
            emit(f, "%s = fptosi double %s to i64", i64, d);
        }
        emit(f, "store i64 %s, ptr %s, align 8", i64, f->intvars[iv].slot);
        return;
    }
    if (st->kind == ST_ALLOCA) {
        char *v = st->ty == REP_DOUBLE ? unbox(g, f, value, sym->ty, line, col)
                                       : box(f, value);
        emit(f, "store %s %s, ptr %s, align 8",
             st->ty == REP_DOUBLE ? "double" : "i64", v, st->ptr);
        return;
    }
    char *cp = cell_ptr(f, st);
    char *slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", slot, cp, OFF_CELL_VALUE);
    char *boxed = box(f, value);
    emit(f, "store i64 %s, ptr %s, align 8", boxed, slot);
    emit_ns_updates(g, f, sym, boxed);
}

static void new_cell(IRGen *g, FnEmitter *f, Sym *sym, Val value) {
    Storage *st = (Storage *)imap_get(&f->storages, sym->id);
    declare(g, "tandem_cell_new", "i64 (i64)");
    char *cell = tmp(f);
    emit(f, "%s = call i64 @tandem_cell_new(i64 %s)", cell, box(f, value));
    emit(f, "store i64 %s, ptr %s, align 8", cell, st->ptr);
}

// ---- boxing --------------------------------------------------------------

static int int_var_find(FnEmitter *f, Sym *sym) {
    if (!sym) return -1;
    for (int i = f->nintvars - 1; i >= 0; i--)
        if (f->intvars[i].sym == sym) return i;
    return -1;
}

static char *box(FnEmitter *f, Val v) {
    if (v.rep == REP_I64) return v.reg;
    if (v.rep == REP_INT) {
        char *d = tmp(f);
        emit(f, "%s = sitofp i64 %s to double", d, v.reg);
        char *out = tmp(f);
        emit(f, "%s = bitcast double %s to i64", out, d);
        return out;
    }
    char *out = tmp(f);
    emit(f, "%s = bitcast double %s to i64", out, v.reg);
    return out;
}

static char *unbox(IRGen *g, FnEmitter *f, Val v, Ty *ty, int line, int col) {
    if (v.rep == REP_DOUBLE) return v.reg;
    if (v.rep == REP_INT) {
        char *out = tmp(f);
        emit(f, "%s = sitofp i64 %s to double", out, v.reg);
        return out;
    }
    bool trusted = ty && ty->k == TY_NUMBER;
    char *boxed = v.reg;
    if (!trusted) {
        char *bad = label(f, "notnum");
        char *ok = label(f, "isnum");
        char *hi = tmp(f);
        emit(f, "%s = lshr i64 %s, 48", hi, boxed);
        char *sub = tmp(f);
        emit(f, "%s = add i64 %s, %s", sub, hi, u64s(TAG_BIAS));
        char *is_num = tmp(f);
        emit(f, "%s = icmp ugt i64 %s, 3", is_num, sub);
        cond_br(f, is_num, ok, bad);
        label_line(f, bad);
        declare(g, "tandem_panic_value", "void (ptr, i64, ptr, i32, i32)");
        emit(f,
             "call void @tandem_panic_value(ptr @%s, i64 %s, ptr @%s, i32 %d, i32 %d)",
             msg_const(g, "Type error: expected a number but got "), boxed,
             msg_const(g, ""), line, col);
        unreachable_(f);
        label_line(f, ok);
    }
    char *out = tmp(f);
    emit(f, "%s = bitcast i64 %s to double", out, boxed);
    return out;
}

// ---- functions -----------------------------------------------------------

static Val make_closure(IRGen *g, FnEmitter *f, FnNode *fn) {
    FnInfo *info = fn->info;
    if (!info->emitted) {
        info->emitted = true;
        emit_function(g, fn, str_fmt("t_fn_%d", info->id));
    }
    int flags = (fn->isGenerator ? FN_GEN : 0) | (fn->isAsync ? FN_ASYNC : 0) |
                (info->isMem ? FN_MEM : 0);
    int min = info->minArgs;
    uint32_t max = info->maxArgs == INT_MAX ? 0xffffffffu : (uint32_t)info->maxArgs;
    declare(g, "tandem_closure_new", "i64 (ptr, i32, i32, i32, i32, i32)");
    char *v = tmp(f);
    emit(f,
         "%s = call i64 @tandem_closure_new(ptr @t_fn_%d, i32 %d, i32 %d, i32 %d, i32 %d, i32 %u)",
         v, info->id, fn->params.len, flags, info->captures.len, min, max);
    // Function#length, which the runtime cannot derive from the argument
    // checks: a required parameter after a defaulted one counts for arity and
    // not for length.
    {
        char *lp = tmp(f);
        emit(f, "%s = inttoptr i64 %s to ptr", lp, ptr_of(f, v));
        char *ls = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", ls, lp, OFF_FN_LENGTH);
        emit(f, "store i32 %d, ptr %s, align 4", info->jsLength, ls);
    }
    if (fn->name) {
        declare(g, "tandem_closure_set_name", "void (i64, ptr)");
        emit(f, "call void @tandem_closure_set_name(i64 %s, ptr @%s)", v,
             msg_const(g, fn->name));
    }
    if (info->captures.len) {
        char *obj = tmp(f);
        emit(f, "%s = inttoptr i64 %s to ptr", obj, ptr_of(f, v));
        for (int i = 0; i < info->captures.len; i++) {
            Sym *sym = info->captures.data[i];
            Storage *st = (Storage *)imap_get(&f->storages, sym->id);
            if (!st) {
                declare_storage(g, f, sym);
                st = (Storage *)imap_get(&f->storages, sym->id);
            }
            char *cell = tmp(f);
            emit(f, "%s = load i64, ptr %s, align 8", cell, st->ptr);
            char *slot = tmp(f);
            emit(f, "%s = getelementptr i8, ptr %s, i64 %d", slot, obj,
                 OFF_FN_CELLS + 8 * i);
            emit(f, "store i64 %s, ptr %s, align 8", cell, slot);
        }
    }
    Val out = {v, REP_I64};
    return out;
}

static void bind_params(IRGen *g, FnEmitter *f, FnNode *fn) {
    FnInfo *info = fn->info;
    for (int index = 0; index < fn->params.len; index++) {
        Param *p = fn->params.data[index];
        Sym *sym = p->sym;
        char *arg;
        if (info->isMem) {
            char *slot = tmp(f);
            emit(f, "%s = getelementptr i8, ptr %%argv, i64 %d", slot, 8 * index);
            arg = tmp(f);
            emit(f, "%s = load i64, ptr %s, align 8", arg, slot);
        } else {
            arg = str_fmt("%%a%d", index);
        }

        if (p->rest) {
            declare(g, "tandem_array_from_range", "i64 (ptr, i32, i32)");
            char *rest = tmp(f);
            emit(f, "%s = call i64 @tandem_array_from_range(ptr %%argv, i32 %d, i32 %%argc)",
                 rest, index);
            arg = rest;
        } else if (p->def) {
            char *def_label = label(f, "def");
            char *join = label(f, "join");
            // The parameter's entry check may already have split the entry
            // block, so the branch comes from the current block, not entry.
            char *from = f->current;
            char *is_undef = tmp(f);
            emit(f, "%s = icmp eq i64 %s, %s", is_undef, arg, u64s(V_UNDEF));
            cond_br(f, is_undef, def_label, join);
            label_line(f, def_label);
            Val dv = emit_expr(g, f, p->def);
            char *boxed = box(f, dv);
            char *def_end = f->current;
            br(f, join);
            label_line(f, join);
            char *phi = tmp(f);
            emit(f, "%s = phi i64 [ %s, %%%s ], [ %s, %%%s ]", phi, arg, from,
                 boxed, def_end);
            arg = phi;
        }

        // A constructor's annotated parameters are checked at every one of its
        // own `new` sites, where the argument types are known, so the callee's
        // check is a second one and redundant -- unless some construction in
        // this program went through a callee the checker could not resolve, in
        // which case no site could vouch for it and the check stays here.
        bool ctor_checked_at_sites = fn->isCtor && !g->a->hasDynamicNew;
        for (int i = 0; i < info->entryChecks.len && !ctor_checked_at_sites; i++) {
            if (info->entryChecks.data[i] != p) continue;
            Node chk;
            memset(&chk, 0, sizeof chk);
            chk.kind = N_CHECK;
            chk.line = p->line;
            chk.col = p->col;
            chk.as.check.ann = p->ann;
            chk.as.check.what = str_fmt("parameter '%s' of %s", param_label(p),
                                        fn->name ? str_fmt("'%s'", fn->name)
                                                 : "anonymous function");
            arg = emit_check(g, f, &chk, arg);
            break;
        }

        declare_storage(g, f, sym);
        Val v = {arg, REP_I64};
        store_sym(g, f, sym, v, p->line, p->col);
    }
}

static void emit_class(IRGen *g, FnEmitter *f, ClassDecl *cls);

static void emit_function(IRGen *g, FnNode *fn, const char *name) {
    FnEmitter *f = (FnEmitter *)arena_alloc(sizeof(FnEmitter));
    memset(f, 0, sizeof *f);
    buf_init(&f->lines);
    buf_init(&f->allocas);
    f->fn = fn;
    f->name = arena_strdup(name);
    f->current = arena_strdup("entry");
    f->entryBlock = arena_strdup("entry");
    if (strcmp(name, "tandem_entry") == 0) g->entry = f;
    if (g->nfns == g->capFns) {
        g->capFns = g->capFns ? g->capFns * 2 : 32;
        g->fns = (FnEmitter **)realloc(g->fns, (size_t)g->capFns * sizeof(FnEmitter *));
    }
    g->fns[g->nfns++] = f;

    FnInfo *info = fn->info;

    // The file a runtime error belongs to; the statement's span is stored as
    // each statement runs.
    if (fn->mod && fn->mod->path)
        emit(f, "store ptr @%s, ptr @tandem_here_file, align 8",
             msg_const(g, fn->mod->path));

    // Every named function keeps a frame in a shadow stack: the entry records
    // the call site the caller just stored, so an assertion failure or an
    // `Error`'s `stack` can print the path that reached it. The frame lives in
    // this function's own stack slot, which is what makes the chain belong to
    // the coroutine that is running rather than to the thread.
    if (fn->name) {
        // Synthesised functions (the entry point, a module initialiser, a
        // field-initialiser body) have no source name and no call site worth
        // printing, so they keep no frame.
        //
        // The five stores below are `tandem_frame_push` written where it runs.
        // Frame is { name, file, line, col, prev }; `line` and `col` are the
        // call site's, which the caller stored in the live-location globals
        // before this call, exactly as the runtime function read them.
        char *slot = alloca_(f, "[5 x i64]", str_fmt("frame%d", f->frameCount++));
        if (ir_frames_off()) {
            declare(g, "tandem_frame_push", "void (ptr, ptr)");
            declare(g, "tandem_frame_pop", "void (ptr)");
            emit(f, "call void @tandem_frame_push(ptr %s, ptr @%s)", slot,
                 msg_const(g, fn->name));
            f->frameSlot = slot;
            f->framePushed = true;
            goto frame_done;
        }
        emit(f, "store ptr @%s, ptr %s, align 8", msg_const(g, fn->name), slot);
        char *cf = field_ptr(f, slot, 8);
        char *file = tmp(f);
        emit(f, "%s = load ptr, ptr @tandem_here_file, align 8", file);
        emit(f, "store ptr %s, ptr %s, align 8", file, cf);
        char *cline = field_ptr(f, slot, 16);
        char *line = tmp(f);
        emit(f, "%s = load i32, ptr @tandem_here_line, align 4", line);
        emit(f, "store i32 %s, ptr %s, align 4", line, cline);
        char *ccol = field_ptr(f, slot, 20);
        char *col = tmp(f);
        emit(f, "%s = load i32, ptr @tandem_here_col, align 4", col);
        emit(f, "store i32 %s, ptr %s, align 4", col, ccol);
        char *cprev = field_ptr(f, slot, 24);
        char *prev = tmp(f);
        emit(f, "%s = load ptr, ptr @tandem_frame_top, align 8", prev);
        emit(f, "store ptr %s, ptr %s, align 8", prev, cprev);
        emit(f, "store ptr %s, ptr @tandem_frame_top, align 8", slot);
        f->frameSlot = slot;
        f->framePushed = true;
    frame_done:;
    }

    if (info->captures.len) {
        // A method's `self` is its receiver, not its closure, so captured
        // cells come from the method closure in the class's table. Ordinary
        // closures hold their own cells.
        char *env = arena_strdup("%self");
        if (fn->owner) {
            declare(g, "tandem_method_closure", "i64 (i64, ptr)");
            char *cl = tmp(f);
            emit(f, "%s = call i64 @tandem_method_closure(i64 %%self, ptr @%s)", cl,
                 msg_const(g, fn->name ? fn->name : "constructor"));
            env = cl;
        }
        char *self_ptr = tmp(f);
        emit(f, "%s = inttoptr i64 %s to ptr", self_ptr, ptr_of(f, env));
        for (int i = 0; i < info->captures.len; i++) {
            Sym *sym = info->captures.data[i];
            char *slot = tmp(f);
            emit(f, "%s = getelementptr i8, ptr %s, i64 %d", slot, self_ptr,
                 OFF_FN_CELLS + 8 * i);
            char *cell = tmp(f);
            emit(f, "%s = load i64, ptr %s, align 8", cell, slot);
            char *holder = alloca_(f, "i64", str_fmt("cell%d", sym->id));
            emit(f, "store i64 %s, ptr %s, align 8", cell, holder);
            Storage *st = (Storage *)arena_alloc(sizeof(Storage));
            st->kind = ST_CELL;
            st->ptr = holder;
            st->ty = REP_I64;
            imap_put(&f->storages, sym->id, st);
        }
    }

    bind_params(g, f, fn);

    if (fn->recvParam) {
        // The instance the call handed over, under the name the first
        // parameter gave it.
        Param *p = fn->recvParam;
        declare_storage(g, f, p->sym);
        Val self = {arena_strdup("%self"), REP_I64};
        store_sym(g, f, p->sym, self, p->line, p->col);
    }

    // A named function expression can call itself through its own name.
    if (!fn->isDecl && fn->name && fn->sym && !fn->owner) {
        declare_storage(g, f, fn->sym);
        Val self = {arena_strdup("%self"), REP_I64};
        store_sym(g, f, fn->sym, self, fn->line, fn->col);
    }

    if (info->arityCheck) {
        int min = info->minArgs;
        int max = info->maxArgs;
        char *ok = label(f, "arity");
        char *bad = label(f, "aritybad");
        // Too few required arguments is an error; extra arguments are
        // tolerated, so a callback with fewer parameters can be called with
        // more (JavaScript-style arity tolerance).
        char *low = tmp(f);
        emit(f, "%s = icmp slt i32 %%argc, %d", low, min);
        cond_br(f, low, bad, ok);
        label_line(f, bad);
        declare(g, "tandem_arity_error", "void (ptr, i32, i32, i32, i32, i32)");
        emit(f,
             "call void @tandem_arity_error(ptr @%s, i32 %d, i32 %d, i32 %%argc, i32 %d, i32 %d)",
             msg_const(g, fn->name ? fn->name : ""), min,
             max == INT_MAX ? 0x7fffffff : max, fn->line, fn->col);
        unreachable_(f);
        label_line(f, ok);
    }

    if (strcmp(name, "tandem_entry") == 0) {
        // Module-level cells are created here, before anything can read
        // them: no Tandem code runs before tandem_entry.
        declare(g, "tandem_cell_new", "i64 (i64)");
        for (int i = 0; i < g->a->syms.len; i++) {
            Sym *s = g->a->syms.data[i];
            if (!s->needsGlobal) continue;
            char *cell = tmp(f);
            emit(f, "%s = call i64 @tandem_cell_new(i64 %s)", cell, u64s(V_UNDEF));
            emit(f, "store i64 %s, ptr @cell_%d, align 8", cell, s->id);
        }
        // A wide literal -- one whose byte length differs from its code-point
        // length -- is allocated once, before any Tandem code runs, so the value
        // a program holds is a string with a capacity word: the runtime records a
        // seek on it and an index walk is linear rather than a re-walk from the
        // nearest end on every read. The allocations are emitted by write_module
        // after every function, because emitting this function is itself what
        // interns the literals of the rest of the module.
        // The function is defined ahead of every other function in the module,
        // because a declaration followed by a definition of the same name is a
        // redefinition in the LLVM this tree builds against.
        declare(g, "tandem_str_new", g_wasm_target ? "i64 (ptr, i32)" : "i64 (ptr, i64)");
        char *lits = tmp(f);
        emit(f, "%s = call i64 @tandem_str_lits(i64 %s)", lits, u64s(V_UNDEF));
        // Imported modules initialise first, deepest dependency first.
        Program *prog = g->a->prog;
        for (int i = 0; i < prog->initOrder.len; i++) {
            Module *m = prog->initOrder.data[i];
            if (m == prog->mainModule) continue;
            emit(f, "call i64 @t_mod_%d(i64 %s, i32 0, %s)", m->id, u64s(V_UNDEF),
                 undef6());
        }
    }

    emit_stmts(g, f, &fn->body->as.block.items);

    if (!f->terminated) ret(f, u64s(V_UNDEF));
    if (f->unwindLabel) {
        // Reached from a call-site check when nothing in this function catches.
        label_line(f, f->unwindLabel);
        ret(f, u64s(V_UNDEF));
    }
}

// ---- classes -------------------------------------------------------------

// Records a module-level global so that it can be defined once and declared
// `external` in the other partitions. See write_module.
static void add_global(IRGen *g, const char *name, const char *type,
                       const char *linkage, const char *body) {
    if (g->ngdefs == g->capGdefs) {
        g->capGdefs = g->capGdefs ? g->capGdefs * 2 : 64;
        g->gdefs = (GlobalDef *)realloc(g->gdefs,
                                        (size_t)g->capGdefs * sizeof(GlobalDef));
    }
    GlobalDef *d = &g->gdefs[g->ngdefs++];
    d->name = arena_strdup(name);
    d->type = arena_strdup(type);
    d->linkage = arena_strdup(linkage);
    d->body = arena_strdup(body);
}

// An i64 global the runtime defines, declared once per generated module.
static void add_external_global_once(IRGen *g, const char *name) {
    for (int i = 0; i < g->ngdefs; i++) {
        if (strcmp(g->gdefs[i].name, name) == 0) return;
    }
    add_global(g, name, "i64", "external global", "0");
}

static char *name_table(IRGen *g, const char *prefix, ClassDecl *cls,
                        ClassFieldVec *fields) {
    if (fields->len == 0) return NULL;
    char *global = str_fmt("@%s_%d", prefix, cls->classId);
    Buf body;
    buf_init(&body);
    buf_str(&body, "[");
    for (int i = 0; i < fields->len; i++) {
        if (i) buf_str(&body, ", ");
        buf_printf(&body, "ptr @%s", msg_const(g, fields->data[i]->name));
    }
    buf_str(&body, "]");
    add_global(g, global, str_fmt("[%d x ptr]", fields->len), "constant", body.data);
    free(body.data);
    return global;
}

// True when the class or one of its bases is provided by the runtime, which
// makes the whole constructor chain a runtime call.
static bool class_chain_has_native(ClassDecl *cls) {
    for (ClassDecl *k = cls; k; k = k->parent) {
        if (k->isNative) return true;
    }
    return false;
}

static void emit_class(IRGen *g, FnEmitter *f, ClassDecl *cls) {
    if (cls->emitted) return;
    cls->emitted = true;
    // A native class has no generated object: the runtime builds it (see
    // read_sym), and its constructor and field initialiser are C functions.
    if (cls->isNative) return;
    if (cls->parent) emit_class(g, f, cls->parent);

    char *field_names = name_table(g, "fn", cls, &cls->fields);
    char *static_names = name_table(g, "sn", cls, &cls->statics);

    char *parent_val = u64s(V_UNDEF);
    if (cls->parent) {
        Val pv = read_sym(g, f, cls->parent->sym);
        parent_val = box(f, pv);
    }
    declare(g, "tandem_class_new", "i64 (ptr, i64, i32, ptr, i32, ptr)");
    char *c = tmp(f);
    emit(f,
         "%s = call i64 @tandem_class_new(ptr @%s, i64 %s, i32 %d, ptr %s, i32 %d, ptr %s)",
         c, msg_const(g, cls->name), parent_val, cls->fields.len,
         field_names ? field_names : "null", cls->statics.len,
         static_names ? static_names : "null");

    declare(g, "tandem_class_add_method", "void (i64, ptr, i64, i32)");
    for (int i = 0; i < cls->methods.len; i++) {
        FnNode *fn = cls->methods.data[i];
        if (fn->isAbstract) continue;
        Val m = make_closure(g, f, fn);
        int kind = fn->isStatic ? 1 : fn->isGetter ? 2 : fn->isSetter ? 3 : 0;
        emit(f, "call void @tandem_class_add_method(i64 %s, ptr @%s, i64 %s, i32 %d)", c,
             msg_const(g, fn->name), m.reg, kind);
    }

    Val ctor = make_closure(g, f, cls->ctorFn);
    declare(g, "tandem_class_set_ctor", "void (i64, i64)");
    emit(f, "call void @tandem_class_set_ctor(i64 %s, i64 %s)", c, ctor.reg);

    Val field_init = make_closure(g, f, cls->fieldInitFn);
    declare(g, "tandem_class_set_field_init", "void (i64, i64)");
    emit(f, "call void @tandem_class_set_field_init(i64 %s, i64 %s)", c, field_init.reg);

    declare(g, "tandem_class_add_interface", "void (i64, i32)");
    for (int i = 0; i < cls->ifaces.len; i++)
        emit(f, "call void @tandem_class_add_interface(i64 %s, i32 %d)", c,
             cls->ifaces.data[i]->id);

    declare_storage(g, f, cls->sym);
    Val cv = {c, REP_I64};
    store_sym(g, f, cls->sym, cv, cls->line, cls->col);
    emit(f, "store i64 %s, ptr @cls_%d, align 8", c, cls->classId);

    if (cls->statics.len) {
        make_closure(g, f, cls->staticInitFn);
        char *r = tmp(f);
        emit(f, "%s = call i64 @t_fn_%d(i64 %s, i32 0, %s)", r,
             cls->staticInitFn->info->id, c, undef6());
    }
}

// ---- statements ----------------------------------------------------------

// A node the parser never made: code generation builds the try/finally that a
// defer lowers to, carrying only the fields it reads.
static Node *synth_stmt(FnEmitter *f, NodeKind kind, const Node *at) {
    Node *n = (Node *)arena_alloc(sizeof(Node));
    memset(n, 0, sizeof *n);
    n->kind = kind;
    n->line = at->line;
    n->col = at->col;
    n->mod = f->fn->mod;
    return n;
}

// A defer protects the rest of its block: emit that rest as the try body and
// the deferred statement as the finalizer. Every exit path already runs a
// finally, and nested defers nest, giving reverse registration order.
static void emit_defer(IRGen *g, FnEmitter *f, NodeVec *body, int at) {
    Node *defer = body->data[at];
    Node *rest = synth_stmt(f, N_BLOCK, defer);
    for (int i = at + 1; i < body->len; i++) {
        NodeKind kind = body->data[i]->kind;
        // Hoisted declarations were already emitted for the whole block.
        if (kind == N_FN_DECL || kind == N_CLASS_DECL || kind == N_IFACE_DECL)
            continue;
        vec_push(rest->as.block.items, body->data[i]);
    }
    Node *n = synth_stmt(f, N_TRY, defer);
    n->as.tryStmt.body = rest;
    n->as.tryStmt.finalizer = defer->as.deferStmt.body;
    emit_try(g, f, n);
}

static void emit_stmts_range(IRGen *g, FnEmitter *f, NodeVec *body, int start) {
    for (int i = start; i < body->len; i++) {
        Node *st = body->data[i];
        if (st->kind == N_FN_DECL || st->kind == N_CLASS_DECL ||
            st->kind == N_IFACE_DECL)
            continue;
        if (st->kind == N_DEFER) {
            if (!f->terminated) emit_defer(g, f, body, i);
            return;
        }
        emit_stmt(g, f, st);
    }
}

static void emit_stmts(IRGen *g, FnEmitter *f, NodeVec *body) {
    // Storage for declarations, then hoisted closures and classes, then the
    // statements.
    for (int i = 0; i < body->len; i++) {
        Node *st = body->data[i];
        if (st->kind == N_DECL && st->as.decl.sym) declare_storage(g, f, st->as.decl.sym);
        if (st->kind == N_FN_DECL && st->as.fnDecl.fn->sym)
            declare_storage(g, f, st->as.fnDecl.fn->sym);
        if (st->kind == N_CLASS_DECL && st->as.classDecl.cls->sym)
            declare_storage(g, f, st->as.classDecl.cls->sym);
    }
    for (int i = 0; i < body->len; i++) {
        Node *st = body->data[i];
        if (st->kind != N_FN_DECL) continue;
        Sym *sym = st->as.fnDecl.fn->sym;
        declare_storage(g, f, sym);
        Val value = make_closure(g, f, st->as.fnDecl.fn);
        store_sym(g, f, sym, value, st->line, st->col);
    }
    for (int i = 0; i < body->len; i++) {
        Node *st = body->data[i];
        if (st->kind == N_CLASS_DECL) emit_class(g, f, st->as.classDecl.cls);
    }
    emit_stmts_range(g, f, body, 0);
}

// `for await (const x of expr)`: every step is a promise, awaited. An async
// generator yields its results through the same shape as an array does, see
// tandem_async_iter_next.
static void emit_for_await(IRGen *g, FnEmitter *f, Node *st) {
    Sym *sym = st->as.forOf.sym;
    Val iter = emit_expr(g, f, st->as.forOf.iter);
    declare(g, "tandem_async_iter_begin", "i64 (i64, i32, i32)");
    char *state = tmp(f);
    emit(f, "%s = call i64 @tandem_async_iter_begin(i64 %s, i32 %d, i32 %d)", state,
         box(f, iter), st->line, st->col);
    emit_exception_check(g, f);

    char *cond = label(f, "awaitcond");
    char *body = label(f, "awaitbody");
    char *exit = label(f, "awaitexit");
    declare_storage(g, f, sym);
    br(f, cond);
    label_line(f, cond);

    declare(g, "tandem_async_iter_next", "i64 (i64)");
    char *promise = tmp(f);
    emit(f, "%s = call i64 @tandem_async_iter_next(i64 %s)", promise, state);
    emit_exception_check(g, f);

    declare(g, "tandem_await", "i64 (i64, i32, i32)");
    char *res = tmp(f);
    emit(f, "%s = call i64 @tandem_await(i64 %s, i32 %d, i32 %d)", res, promise,
         st->line, st->col);
    emit_exception_check(g, f);

    char *ptr = tmp(f);
    emit(f, "%s = inttoptr i64 %s to ptr", ptr, ptr_of(f, res));
    char *done_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", done_slot, ptr, OFF_RESULT_DONE);
    char *done = tmp(f);
    emit(f, "%s = load i32, ptr %s, align 4", done, done_slot);
    char *is_done = tmp(f);
    emit(f, "%s = icmp ne i32 %s, 0", is_done, done);
    cond_br(f, is_done, exit, body);

    label_line(f, body);
    char *value_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", value_slot, ptr, OFF_RESULT_VALUE);
    char *item = tmp(f);
    emit(f, "%s = load i64, ptr %s, align 8", item, value_slot);

    Val value = {item, REP_I64};
    if (st->as.forOf.ann) {
        Node chk;
        memset(&chk, 0, sizeof chk);
        chk.kind = N_CHECK;
        chk.line = st->line;
        chk.col = st->col;
        chk.as.check.ann = st->as.forOf.ann;
        chk.as.check.what = str_fmt("'%s'", st->as.forOf.name);
        value.reg = emit_check(g, f, &chk, item);
    }
    if (sym->captured) new_cell(g, f, sym, value);
    else store_sym(g, f, sym, value, st->line, st->col);

    push_loop(f, exit, cond);
    emit_stmt(g, f, st->as.forOf.body);
    pop_loop(f);
    br(f, cond);
    label_line(f, exit);
}

static void emit_for_of(IRGen *g, FnEmitter *f, Node *st) {
    if (st->as.forOf.isAwait) {
        emit_for_await(g, f, st);
        return;
    }
    Sym *sym = st->as.forOf.sym;
    Val iter = emit_expr(g, f, st->as.forOf.iter);
    Ty *ity = st->as.forOf.iter->t ? st->as.forOf.iter->t : T_unknown;
    char *cond = label(f, "ofcond");
    char *body = label(f, "ofbody");
    char *step = label(f, "ofstep");
    char *exit = label(f, "ofexit");

    if (ity->k == TY_ARRAY) {
        declare_storage(g, f, sym);
        char *arr = as_ptr(f, box(f, iter));
        char *len_slot = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", len_slot, arr, OFF_ARR_LEN);
        char *len = tmp(f);
        emit(f, "%s = load i32, ptr %s, align 4", len, len_slot);
        char *data_slot = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", data_slot, arr, OFF_ARR_DATA);
        char *data = tmp(f);
        emit(f, "%s = load ptr, ptr %s, align 8", data, data_slot);
        char *idx = alloca_(f, "i64", str_fmt("of%d", sym->id));
        emit(f, "store i64 0, ptr %s, align 8", idx);
        br(f, cond);
        label_line(f, cond);
        char *i = tmp(f);
        emit(f, "%s = load i64, ptr %s, align 8", i, idx);
        char *len64 = tmp(f);
        emit(f, "%s = zext i32 %s to i64", len64, len);
        char *more = tmp(f);
        emit(f, "%s = icmp ult i64 %s, %s", more, i, len64);
        cond_br(f, more, body, exit);
        label_line(f, body);
        char *slot = tmp(f);
        emit(f, "%s = getelementptr i64, ptr %s, i64 %s", slot, data, i);
        char *item = tmp(f);
        emit(f, "%s = load i64, ptr %s, align 8", item, slot);
        Val item_val = {item, REP_I64};

        // bind the loop variable
        Val value = item_val;
        if (st->as.forOf.ann) {
            Node chk;
            memset(&chk, 0, sizeof chk);
            chk.kind = N_CHECK;
            chk.line = st->line;
            chk.col = st->col;
            chk.as.check.ann = st->as.forOf.ann;
            chk.as.check.what = str_fmt("'%s'", st->as.forOf.name);
            char *checked = emit_check(g, f, &chk, item);
            value.reg = checked;
        }
        if (sym->captured) new_cell(g, f, sym, value);
        else store_sym(g, f, sym, value, st->line, st->col);

        push_loop(f, exit, step);
        emit_stmt(g, f, st->as.forOf.body);
        pop_loop(f);
        br(f, step);
        label_line(f, step);
        char *next = tmp(f);
        emit(f, "%s = add i64 %s, 1", next, i);
        emit(f, "store i64 %s, ptr %s, align 8", next, idx);
        br(f, cond);
        label_line(f, exit);
        return;
    }

    // A coroutine known statically needs no iterator object: resume it
    // directly and test the flag the resume returns. This is the shape of
    // `for (const v of someGenerator())`, and it is the hot loop of any
    // generator-driven program.
    if (ity->k == TY_COROUTINE) {
        declare_storage(g, f, sym);
        char *coro = box(f, iter);
        char *itemSlot = alloca_(f, "i64", str_fmt("ofv%d", sym->id));
        br(f, cond);
        label_line(f, cond);
        declare(g, "tandem_coro_resume_raw", "i1 (i64, i64, ptr)");
        char *finished = tmp(f);
        emit(f, "%s = call i1 @tandem_coro_resume_raw(i64 %s, i64 %s, ptr %s)",
             finished, coro, u64s(V_UNDEF), itemSlot);
        emit_exception_check(g, f);
        cond_br(f, finished, exit, body);
        label_line(f, body);
        char *item = tmp(f);
        emit(f, "%s = load i64, ptr %s, align 8", item, itemSlot);

        Val value = {item, REP_I64};
        if (st->as.forOf.ann) {
            Node chk;
            memset(&chk, 0, sizeof chk);
            chk.kind = N_CHECK;
            chk.line = st->line;
            chk.col = st->col;
            chk.as.check.ann = st->as.forOf.ann;
            chk.as.check.what = str_fmt("'%s'", st->as.forOf.name);
            value.reg = emit_check(g, f, &chk, item);
        }
        if (sym->captured) new_cell(g, f, sym, value);
        else store_sym(g, f, sym, value, st->line, st->col);

        push_loop(f, exit, cond);
        emit_stmt(g, f, st->as.forOf.body);
        pop_loop(f);
        br(f, cond);
        label_line(f, exit);
        return;
    }

    // Generic iterator: arrays, strings and coroutines. The runtime sets the
    // done flag when a step finds nothing, so step first and test after.
    declare(g, "tandem_iter_begin", "i64 (i64, i32, i32)");
    declare(g, "tandem_iter_step", "i64 (i64)");
    char *state = tmp(f);
    emit(f, "%s = call i64 @tandem_iter_begin(i64 %s, i32 %d, i32 %d)", state,
         box(f, iter), st->line, st->col);
    declare_storage(g, f, sym);
    br(f, cond);
    label_line(f, cond);
    char *item = tmp(f);
    emit(f, "%s = call i64 @tandem_iter_step(i64 %s)", item, state);
    emit_exception_check(g, f);
    char *done = emit_iter_done(f, state);
    cond_br(f, done, exit, body);
    label_line(f, body);

    Val value = {item, REP_I64};
    if (st->as.forOf.ann) {
        Node chk;
        memset(&chk, 0, sizeof chk);
        chk.kind = N_CHECK;
        chk.line = st->line;
        chk.col = st->col;
        chk.as.check.ann = st->as.forOf.ann;
        chk.as.check.what = str_fmt("'%s'", st->as.forOf.name);
        value.reg = emit_check(g, f, &chk, item);
    }
    if (sym->captured) new_cell(g, f, sym, value);
    else store_sym(g, f, sym, value, st->line, st->col);

    push_loop(f, exit, cond);
    emit_stmt(g, f, st->as.forOf.body);
    pop_loop(f);
    br(f, cond);
    label_line(f, exit);
}

// ---- try / catch / finally -----------------------------------------------

static void fin_push(FnEmitter *f, FnFinally ctx) {
    if (f->nfinallies == f->capFinallies) {
        int old = f->capFinallies;
        f->capFinallies = old ? old * 2 : 4;
        f->finallies = (FnFinally *)arena_realloc(
            f->finallies, sizeof(FnFinally) * (size_t)old,
            sizeof(FnFinally) * (size_t)f->capFinallies);
    }
    f->finallies[f->nfinallies++] = ctx;
}

// If the exception target is the enclosing finally, make sure it dispatches as
// a plain exception once its finalizer has run.
static void reset_finally_reason(FnEmitter *f, const char *target) {
    if (f->nfinallies > 0 &&
        strcmp(target, f->finallies[f->nfinallies - 1].label) == 0)
        emit(f, "store i32 0, ptr %s, align 4", f->finallies[f->nfinallies - 1].reason);
}

static void emit_try(IRGen *g, FnEmitter *f, Node *st) {
    bool has_fin = st->as.tryStmt.finalizer != NULL;
    char *after = label(f, "aftertry");
    FnFinally ctx;
    memset(&ctx, 0, sizeof ctx);

    if (has_fin) {
        ctx.label = label(f, "finally");
        ctx.reason = alloca_(f, "i32", str_fmt("fin%d", f->n++));
        emit(f, "store i32 0, ptr %s, align 4", ctx.reason);
        ctx.saved = alloca_(f, "i64", str_fmt("finex%d", f->n++));
        ctx.had = alloca_(f, "i32", str_fmt("finhad%d", f->n++));
        ctx.breakDepth = f->breakLabels.len;
        ctx.continueDepth = f->continueLabels.len;
        ctx.breakTarget =
            ctx.breakDepth ? f->breakLabels.data[ctx.breakDepth - 1] : NULL;
        ctx.continueTarget =
            ctx.continueDepth ? f->continueLabels.data[ctx.continueDepth - 1] : NULL;
        if (!f->retvalSlot) f->retvalSlot = alloca_(f, "i64", "finret");
        fin_push(f, ctx);
        vec_push(f->catchLabels, ctx.label);
    }

    if (st->as.tryStmt.handler) {
        char *catch_label = label(f, "catch");
        vec_push(f->catchLabels, catch_label);
        emit_stmt(g, f, st->as.tryStmt.body);
        f->catchLabels.len--;
        if (!f->terminated) {
            if (has_fin) {
                emit(f, "store i32 0, ptr %s, align 4", ctx.reason);
                br(f, ctx.label);
            } else {
                br(f, after);
            }
        }
        label_line(f, catch_label);
        char *ex = tmp(f);
        emit(f, "%s = load i64, ptr @tandem_exception_value, align 8", ex);
        emit(f, "store i32 0, ptr @tandem_exception_flag, align 4");
        emit(f, "store i64 %s, ptr @tandem_exception_value, align 8", u64s(V_UNDEF));
        if (st->as.tryStmt.sym) {
            Sym *sym = st->as.tryStmt.sym;
            declare_storage(g, f, sym);
            store_sym(g, f, sym, (Val){ex, REP_I64}, st->line, st->col);
        }
        emit_stmt(g, f, st->as.tryStmt.handler);
    } else {
        emit_stmt(g, f, st->as.tryStmt.body);
    }

    if (!has_fin) {
        br(f, after);
        label_line(f, after);
        return;
    }

    f->catchLabels.len--;
    f->nfinallies--;

    if (!f->terminated) {
        emit(f, "store i32 0, ptr %s, align 4", ctx.reason);
        br(f, ctx.label);
    }

    label_line(f, ctx.label);
    // Park any exception in flight while the finalizer runs, so that a try
    // inside the finalizer cannot mistake it for its own.
    char *flag = tmp(f);
    emit(f, "%s = load i32, ptr @tandem_exception_flag, align 4", flag);
    char *pending = tmp(f);
    emit(f, "%s = icmp ne i32 %s, 0", pending, flag);
    emit(f, "store i32 0, ptr @tandem_exception_flag, align 4");
    char *saved = tmp(f);
    emit(f, "%s = load i64, ptr @tandem_exception_value, align 8", saved);
    emit(f, "store i64 %s, ptr @tandem_exception_value, align 8", u64s(V_UNDEF));
    emit(f, "store i64 %s, ptr %s, align 8", saved, ctx.saved);
    char *had = tmp(f);
    emit(f, "%s = zext i1 %s to i32", had, pending);
    emit(f, "store i32 %s, ptr %s, align 4", had, ctx.had);

    emit_stmt(g, f, st->as.tryStmt.finalizer);

    if (!f->terminated) {
        char *nf = tmp(f);
        emit(f, "%s = load i32, ptr @tandem_exception_flag, align 4", nf);
        char *np = tmp(f);
        emit(f, "%s = icmp ne i32 %s, 0", np, nf);
        char *prop = label(f, "finprop");
        char *check_saved = label(f, "finchk");
        cond_br(f, np, prop, check_saved);

        // A new exception from the finalizer wins.
        label_line(f, prop);
        {
            const char *target = exception_target(f);
            reset_finally_reason(f, target);
            br(f, target);
        }

        label_line(f, check_saved);
        char *h = tmp(f);
        emit(f, "%s = load i32, ptr %s, align 4", h, ctx.had);
        char *hb = tmp(f);
        emit(f, "%s = icmp ne i32 %s, 0", hb, h);
        char *rethrow = label(f, "finrethrow");
        char *dispatch = label(f, "findisp");
        cond_br(f, hb, rethrow, dispatch);

        // The exception the finally was entered with continues outward.
        label_line(f, rethrow);
        {
            char *sv = tmp(f);
            emit(f, "%s = load i64, ptr %s, align 8", sv, ctx.saved);
            emit(f, "store i64 %s, ptr @tandem_exception_value, align 8", sv);
            emit(f, "store i32 1, ptr @tandem_exception_flag, align 4");
            const char *target = exception_target(f);
            reset_finally_reason(f, target);
            br(f, target);
        }

        // Otherwise resume whatever exit entered the finally.
        label_line(f, dispatch);
        char *r = tmp(f);
        emit(f, "%s = load i32, ptr %s, align 4", r, ctx.reason);
        char *is_ret = tmp(f);
        emit(f, "%s = icmp eq i32 %s, 2", is_ret, r);
        char *ret_blk = label(f, "finret");
        char *not_ret = label(f, "finnret");
        cond_br(f, is_ret, ret_blk, not_ret);

        label_line(f, ret_blk);
        if (f->nfinallies > 0) {
            FnFinally *outer = &f->finallies[f->nfinallies - 1];
            emit(f, "store i32 2, ptr %s, align 4", outer->reason);
            br(f, outer->label);
        } else {
            char *rv = tmp(f);
            emit(f, "%s = load i64, ptr %s, align 8", rv, f->retvalSlot);
            ret(f, rv);
        }

        label_line(f, not_ret);
        char *is_brk = tmp(f);
        emit(f, "%s = icmp eq i32 %s, 3", is_brk, r);
        char *brk_blk = label(f, "finbrk");
        char *not_brk = label(f, "finnbrk");
        cond_br(f, is_brk, brk_blk, not_brk);

        label_line(f, brk_blk);
        if (f->nfinallies > 0 &&
            ctx.breakDepth - 1 < f->finallies[f->nfinallies - 1].breakDepth) {
            FnFinally *outer = &f->finallies[f->nfinallies - 1];
            emit(f, "store i32 3, ptr %s, align 4", outer->reason);
            br(f, outer->label);
        } else {
            br(f, ctx.breakTarget ? ctx.breakTarget : after);
        }

        label_line(f, not_brk);
        char *is_cnt = tmp(f);
        emit(f, "%s = icmp eq i32 %s, 4", is_cnt, r);
        char *cnt_blk = label(f, "fincnt");
        char *norm_blk = label(f, "finnorm");
        cond_br(f, is_cnt, cnt_blk, norm_blk);

        label_line(f, cnt_blk);
        if (f->nfinallies > 0 &&
            ctx.continueDepth - 1 < f->finallies[f->nfinallies - 1].continueDepth) {
            FnFinally *outer = &f->finallies[f->nfinallies - 1];
            emit(f, "store i32 4, ptr %s, align 4", outer->reason);
            br(f, outer->label);
        } else {
            br(f, ctx.continueTarget ? ctx.continueTarget : after);
        }

        label_line(f, norm_blk);
    }
    br(f, after);
    label_line(f, after);
}

// `for (let i = A; i < B; i++) arr.push(X)` where the body is that one
// statement: the loop appends exactly `B - A` times, and nothing in it can
// change how many times that is. This is the shape C pays a `calloc` for and
// the shape that costs about ten instructions a slot through `push`, and two
// cases come out of it.
//
// X is a literal: one reservation and a fill replaces the loop, and a row of
// zeroes is a memset (`tandem_array_fill_loop`).
//
// X is computed: the trip count is reserved up front and the loop runs as
// written, with every store finding room -- no capacity test and no call per
// element (`tandem_array_reserve_loop`).
//
// The second case is safe only while X cannot reach the array: a call in X
// could push into `arr` and leave the reservation short, so an X containing any
// call is left alone and the loop takes the ordinary path. A bound that could
// have side effects is refused for the same reason, as is a body that is
// anything other than one push.
static bool is_loop_var_name(Node *n, Sym *sym) {
    return n && n->kind == N_NAME && n->as.name.sym == sym;
}

static bool no_side_effects(Node *n) {
    if (!n) return false;
    if (n->kind == N_NUM || n->kind == N_NAME) return true;
    if (n->kind == N_MEMBER) return no_side_effects(n->as.member.object);
    return false;
}

// What a reserved-append loop may compute per iteration. Anything that is not
// listed here -- a call above all -- could observe or change the array between
// the reservation and the store, so it falls back to the ordinary loop.
static bool append_value_ok(Node *n) {
    if (!n) return false;
    switch (n->kind) {
        case N_NUM:
        case N_NAME:
        case N_MEMBER:
            return no_side_effects(n);
        case N_STR:
            return true;
        case N_BINARY:
            return append_value_ok(n->as.binary.left) &&
                   append_value_ok(n->as.binary.right);
        case N_UNARY:
            return append_value_ok(n->as.unary.arg);
        case N_INDEX:
            return append_value_ok(n->as.index.object) &&
                   append_value_ok(n->as.index.index);
        default:
            return false;
    }
}

static bool push_stmt_parts(Node *st, Node **recv_expr, Node **arg) {
    if (st->kind != N_EXPR_STMT) return false;
    Node *call = st->as.exprStmt.expr;
    if (!call || call->kind != N_CALL) return false;
    if (call->as.call.methodId != CG_M_ARR_PUSH ||
        call->as.call.args.len != 1)
        return false;
    Node *callee = call->as.call.callee;
    if (!callee || callee->kind != N_MEMBER) return false;
    Node *recv = callee->as.member.object;
    if (!recv || recv->kind != N_NAME || !recv->as.name.sym) return false;
    Node *a = call->as.call.args.data[0];
    if (!append_value_ok(a)) return false;
    *recv_expr = recv;
    *arg = a;
    return true;
}

static bool expr_mentions_sym(Node *e, Sym *sym) {
    if (!e) return false;
    switch (e->kind) {
    case N_NUM:
    case N_STR:
    case N_BOOL:
    case N_NULL:
    case N_UNDEF:
        return false;
    case N_NAME:
        return e->as.name.sym == sym;
    case N_UNARY:
        return expr_mentions_sym(e->as.unary.arg, sym);
    case N_POSTFIX:
        return expr_mentions_sym(e->as.postfix.arg, sym);
    case N_BINARY:
        return expr_mentions_sym(e->as.binary.left, sym) ||
               expr_mentions_sym(e->as.binary.right, sym);
    case N_LOGICAL:
        return expr_mentions_sym(e->as.logical.left, sym) ||
               expr_mentions_sym(e->as.logical.right, sym);
    case N_TERNARY:
        return expr_mentions_sym(e->as.ternary.cond, sym) ||
               expr_mentions_sym(e->as.ternary.then, sym) ||
               expr_mentions_sym(e->as.ternary.els, sym);
    case N_ASSIGN:
        return expr_mentions_sym(e->as.assign.target, sym) ||
               expr_mentions_sym(e->as.assign.value, sym);
    case N_INDEX:
        return expr_mentions_sym(e->as.index.object, sym) ||
               expr_mentions_sym(e->as.index.index, sym);
    case N_MEMBER:
        return expr_mentions_sym(e->as.member.object, sym);
    case N_CALL: {
        if (expr_mentions_sym(e->as.call.callee, sym)) return true;
        for (int i = 0; i < e->as.call.args.len; i++)
            if (expr_mentions_sym(e->as.call.args.data[i], sym)) return true;
        return false;
    }
    case N_ARRAY:
        for (int i = 0; i < e->as.block.items.len; i++)
            if (expr_mentions_sym(e->as.block.items.data[i], sym)) return true;
        return false;
    default:
        return true;
    }
}

static bool stmt_mentions_sym(Node *st, Sym *sym, Node *skip) {
    if (!st || st == skip) return false;
    switch (st->kind) {
    case N_BLOCK:
        for (int i = 0; i < st->as.block.items.len; i++)
            if (stmt_mentions_sym(st->as.block.items.data[i], sym, skip))
                return true;
        return false;
    case N_EXPR_STMT:
        return expr_mentions_sym(st->as.exprStmt.expr, sym);
    case N_DECL:
        return st->as.decl.sym == sym ||
               expr_mentions_sym(st->as.decl.init, sym);
    case N_FOR:
        return stmt_mentions_sym(st->as.forLoop.init, sym, skip) ||
               expr_mentions_sym(st->as.forLoop.cond, sym) ||
               expr_mentions_sym(st->as.forLoop.update, sym) ||
               stmt_mentions_sym(st->as.forLoop.body, sym, skip);
    case N_IF:
        return expr_mentions_sym(st->as.ifs.cond, sym) ||
               stmt_mentions_sym(st->as.ifs.then, sym, skip) ||
               stmt_mentions_sym(st->as.ifs.els, sym, skip);
    case N_WHILE:
        return expr_mentions_sym(st->as.whileLoop.cond, sym) ||
               stmt_mentions_sym(st->as.whileLoop.body, sym, skip);
    case N_DO_WHILE:
        return stmt_mentions_sym(st->as.doWhile.body, sym, skip) ||
               expr_mentions_sym(st->as.doWhile.cond, sym);
    case N_RETURN:
        return expr_mentions_sym(st->as.ret.arg, sym);
    case N_EMPTY:
        return false;
    default:
        return true;
    }
}

// The edit-distance matrix build: an outer counted loop that makes one numeric
// row per pass, fills it with zeroes, and appends it to a matrix. Replaced by
// one `tandem_matrix_new` call that carves every row in a single arena pass.
// The idiom is only taken when the row binding is used nowhere but inside this
// loop, the loop counter is used nowhere but inside it, and the row's length
// does not depend on the outer counter (a ragged row keeps the general path).
static bool try_matrix_build_loop(IRGen *g, FnEmitter *f, Node *st) {
    Node *init = st->as.forLoop.init, *cond = st->as.forLoop.cond;
    Node *upd = st->as.forLoop.update, *body = st->as.forLoop.body;
    if (!init || !cond || !upd || !body) return false;
    if (init->kind != N_DECL || !init->as.decl.sym || !init->as.decl.init)
        return false;
    if (init->as.decl.init->kind != N_NUM ||
        init->as.decl.init->as.num.value != 0.0)
        return false;
    Sym *isym = init->as.decl.sym;
    if (isym->captured) return false;
    if (cond->kind != N_BINARY) return false;
    BinOp op = cond->as.binary.op;
    if (op != OP_LT && op != OP_LE) return false;
    if (!is_loop_var_name(cond->as.binary.left, isym)) return false;
    Node *rowsb = cond->as.binary.right;
    if (!no_side_effects(rowsb) || expr_mentions_sym(rowsb, isym)) return false;
    if (upd->kind != N_POSTFIX || upd->as.postfix.op != OP_INC) return false;
    if (!is_loop_var_name(upd->as.postfix.arg, isym)) return false;
    if (body->kind != N_BLOCK || body->as.block.items.len != 3) return false;
    Node *rowdecl = body->as.block.items.data[0];
    Node *fill = body->as.block.items.data[1];
    Node *push = body->as.block.items.data[2];
    if (rowdecl->kind != N_DECL || !rowdecl->as.decl.sym) return false;
    Sym *row = rowdecl->as.decl.sym;
    if (row->captured) return false;
    if (!row->ty || row->ty->k != TY_ARRAY || !row->ty->elem ||
        row->ty->elem->k != TY_NUMBER)
        return false;
    Node *rowinit = rowdecl->as.decl.init;
    if (!rowinit || rowinit->kind != N_ARRAY ||
        rowinit->as.block.items.len != 0)
        return false;
    if (fill->kind != N_FOR) return false;
    Node *fi = fill->as.forLoop.init, *fc = fill->as.forLoop.cond;
    Node *fu = fill->as.forLoop.update, *fb = fill->as.forLoop.body;
    if (!fi || fi->kind != N_DECL || !fi->as.decl.sym || !fi->as.decl.init)
        return false;
    if (fi->as.decl.init->kind != N_NUM ||
        fi->as.decl.init->as.num.value != 0.0)
        return false;
    Sym *jsym = fi->as.decl.sym;
    if (jsym->captured) return false;
    if (!fc || fc->kind != N_BINARY) return false;
    BinOp fop = fc->as.binary.op;
    if (fop != OP_LT && fop != OP_LE) return false;
    if (!is_loop_var_name(fc->as.binary.left, jsym)) return false;
    Node *colsb = fc->as.binary.right;
    if (!no_side_effects(colsb) || expr_mentions_sym(colsb, isym) ||
        expr_mentions_sym(colsb, row))
        return false;
    if (!fu || fu->kind != N_POSTFIX || fu->as.postfix.op != OP_INC)
        return false;
    if (!is_loop_var_name(fu->as.postfix.arg, jsym)) return false;
    Node *fs = fb;
    if (fs && fs->kind == N_BLOCK && fs->as.block.items.len == 1)
        fs = fs->as.block.items.data[0];
    Node *frecv, *farg;
    if (!push_stmt_parts(fs, &frecv, &farg)) return false;
    if (frecv->as.name.sym != row) return false;
    if (farg->kind != N_NUM) return false;
    Node *mrecv, *marg;
    if (!push_stmt_parts(push, &mrecv, &marg)) return false;
    if (marg->kind != N_NAME || marg->as.name.sym != row) return false;
    Sym *mat = mrecv->as.name.sym;
    if (!mat || mat == row || mat == isym) return false;
    if (!mat->ty || mat->ty->k != TY_ARRAY || !mat->ty->elem ||
        mat->ty->elem->k != TY_ARRAY)
        return false;
    Node *fnbody = f->fn ? f->fn->body : NULL;
    if (!fnbody) return false;
    if (stmt_mentions_sym(fnbody, row, st)) return false;
    if (stmt_mentions_sym(fnbody, isym, st)) return false;

    int headers_before = f->nheaders, wholes_before = f->nwholes;
    int unchecked_before = f->nunchecked;
    declare(g, "tandem_matrix_new", "i64 (double, double, double)");
    char *rows_d = unbox(g, f, emit_expr(g, f, rowsb), T_f64, st->line, st->col);
    if (op == OP_LE) {
        char *t = tmp(f);
        emit(f, "%s = fadd double %s, %s", t, rows_d, double_lit(1.0));
        rows_d = t;
    }
    char *cols_d = unbox(g, f, emit_expr(g, f, colsb), T_f64, st->line, st->col);
    if (fop == OP_LE) {
        char *t = tmp(f);
        emit(f, "%s = fadd double %s, %s", t, cols_d, double_lit(1.0));
        cols_d = t;
    }
    char *fill_d = double_lit(farg->as.num.value);
    char *rv = tmp(f);
    emit(f, "%s = call i64 @tandem_matrix_new(double %s, double %s, double %s)",
         rv, rows_d, cols_d, fill_d);
    char *failed = tmp(f);
    emit(f, "%s = icmp eq i64 %s, 0", failed, rv);
    char *fast = label(f, "matbuildfast");
    char *slow = label(f, "matbuildslow");
    char *done = label(f, "matbuilddone");
    cond_br(f, failed, slow, fast);
    label_line(f, fast);
    Val mv = {rv, REP_I64};
    store_sym(g, f, mat, mv, st->line, st->col);
    br(f, done);
    label_line(f, slow);
    declare_storage(g, f, isym);
    emit_stmt(g, f, init);
    {
        char *exit = label(f, "forexit");
        emit_for_body(g, f, st, isym, exit);
        label_line(f, exit);
    }
    br(f, done);
    label_line(f, done);
    f->nheaders = headers_before;
    f->nwholes = wholes_before;
    f->nunchecked = unchecked_before;
    return true;
}

static bool try_push_loop(IRGen *g, FnEmitter *f, Node *st) {
    Node *init = st->as.forLoop.init, *cond = st->as.forLoop.cond;
    Node *upd = st->as.forLoop.update, *body = st->as.forLoop.body;
    if (!init || !cond || !upd || !body) return false;
    if (init->kind != N_DECL || !init->as.decl.sym || !init->as.decl.init)
        return false;
    if (init->as.decl.init->kind != N_NUM) return false;
    Sym *sym = init->as.decl.sym;
    if (sym->captured) return false;
    if (cond->kind != N_BINARY) return false;
    BinOp op = cond->as.binary.op;
    if (op != OP_LT && op != OP_LE) return false;
    if (!is_loop_var_name(cond->as.binary.left, sym)) return false;
    if (!no_side_effects(cond->as.binary.right)) return false;
    if (upd->kind != N_POSTFIX || upd->as.postfix.op != OP_INC) return false;
    if (!is_loop_var_name(upd->as.postfix.arg, sym)) return false;

    Node *recvx[8], *args[8];
    Sym *recvs[8];
    int npush = 0;
    if (body->kind == N_BLOCK) {
        for (int i = 0; i < body->as.block.items.len; i++) {
            if (npush >= 8) return false;
            if (!push_stmt_parts(body->as.block.items.data[i], &recvx[npush],
                                 &args[npush]))
                return false;
            recvs[npush] = recvx[npush]->as.name.sym;
            for (int j = 0; j < npush; j++)
                if (recvs[j] == recvs[npush]) return false;
            npush++;
        }
    } else {
        if (!push_stmt_parts(body, &recvx[0], &args[0])) return false;
        recvs[0] = recvx[0]->as.name.sym;
        npush = 1;
    }
    if (npush == 0 || f->nreserved + npush > 8) return false;
    bool constant = npush == 1 && args[0]->kind == N_NUM;

    declare_storage(g, f, sym);
    Val from = emit_expr(g, f, init->as.decl.init);
    emit_stmt(g, f, init);
    Val arrs[8];
    for (int i = 0; i < npush; i++) arrs[i] = emit_expr(g, f, recvx[i]);
    Val bound = emit_expr(g, f, cond->as.binary.right);
    int headers_before = f->nheaders, wholes_before = f->nwholes;
    int unchecked_before = f->nunchecked;
    int nres_before = f->nreserved;
    Sym *res_before[8];
    for (int i = 0; i < nres_before; i++) res_before[i] = f->reserved_syms[i];
    int inclusive = op == OP_LE ? 1 : 0;

    if (constant) {
        Val value = emit_expr(g, f, args[0]);
        bool zero = args[0]->kind == N_NUM && args[0]->as.num.value == 0.0;
        char *res = tmp(f);
        char *slow = label(f, "fillslow");
        char *done = label(f, "filldone");
        if (zero) {
            // The row-of-zeroes fill has its own entry: no value argument, no
            // tagged-value conversion, and no generic value path, which is the
            // whole of the array fill in a Levenshtein matrix row.
            declare(g, "tandem_array_fill_zero",
                    "i32 (i64, double, double, i32)");
            char *from_d = unbox(g, f, from, T_f64, st->line, st->col);
            char *bound_d = unbox(g, f, bound, T_f64, st->line, st->col);
            emit(f, "%s = call i32 @tandem_array_fill_zero(i64 %s, double %s, "
                    "double %s, i32 %d)",
                 res, box(f, arrs[0]), from_d, bound_d, inclusive);
        } else {
            declare(g, "tandem_array_fill_loop",
                    "i32 (i64, i64, i64, i64, i32)");
            emit(f,
                 "%s = call i32 @tandem_array_fill_loop(i64 %s, i64 %s, i64 %s, "
                 "i64 %s, i32 %d)",
                 res, box(f, arrs[0]), box(f, value), box(f, from), box(f, bound),
                 inclusive);
        }
        char *fell_back = tmp(f);
        emit(f, "%s = icmp eq i32 %s, 0", fell_back, res);
        cond_br(f, fell_back, slow, done);
        label_line(f, slow);
        char *exit = label(f, "forexit");
        emit_for_body(g, f, st, sym, exit);
        label_line(f, exit);
        br(f, done);
        label_line(f, done);
        f->nheaders = headers_before;
        f->nwholes = wholes_before;
        f->nunchecked = unchecked_before;
        return true;
    }

    // The loop's stores go straight into the payload, so each buffer has to
    // be told what they are before the loop starts: every one of them a
    // string, or not. A body of more than one push reserves every receiver,
    // and the fast arm stores into all of them with no capacity test.
    declare(g, "tandem_array_note_loop_strings", "void (i64, i32)");
    for (int i = 0; i < npush; i++)
        emit(f, "call void @tandem_array_note_loop_strings(i64 %s, i32 %d)",
             box(f, arrs[i]), is_string_expr(args[i]) ? 1 : 0);
    declare(g, "tandem_array_reserve_loop", "i32 (i64, i64, i64, i32)");
    char *all_ok = NULL;
    for (int i = 0; i < npush; i++) {
        char *res = tmp(f);
        emit(f,
             "%s = call i32 @tandem_array_reserve_loop(i64 %s, i64 %s, i64 %s, "
             "i32 %d)",
             res, box(f, arrs[i]), box(f, from), box(f, bound), inclusive);
        char *ok = tmp(f);
        emit(f, "%s = icmp ne i32 %s, 0", ok, res);
        if (!all_ok) {
            all_ok = ok;
        } else {
            char *both = tmp(f);
            emit(f, "%s = and i1 %s, %s", both, all_ok, ok);
            all_ok = both;
        }
    }
    char *slow = label(f, "resslow");
    char *fast = label(f, "resfast");
    char *done = label(f, "resdone");
    cond_br(f, all_ok, fast, slow);

    label_line(f, fast);
    for (int i = 0; i < npush; i++)
        f->reserved_syms[f->nreserved++] = recvs[i];
    // A pushed literal or a name already holds its value: nothing in this
    // loop can call, so nothing can raise the exception flag or read the
    // span. The store and the test are dropped on the fast arm only.
    bool quiet_before = f->quiet_body;
    bool quiet_args = true;
    for (int i = 0; i < npush; i++)
        if (!(args[i]->kind == N_STR || args[i]->kind == N_NUM ||
              args[i]->kind == N_NAME))
            quiet_args = false;
    f->quiet_body = quiet_before || quiet_args;
    char *exit_fast = label(f, "forexit");
    emit_for_body(g, f, st, sym, exit_fast);
    label_line(f, exit_fast);
    f->quiet_body = quiet_before;
    f->nreserved = nres_before;
    for (int i = 0; i < nres_before; i++) f->reserved_syms[i] = res_before[i];
    br(f, done);

    label_line(f, slow);
    char *exit_slow = label(f, "forexit");
    emit_for_body(g, f, st, sym, exit_slow);
    label_line(f, exit_slow);
    br(f, done);

    label_line(f, done);
    f->nheaders = headers_before;
    f->nwholes = wholes_before;
    f->nunchecked = unchecked_before;
    return true;
}


// A counted loop whose body is one `b.append("literal")` on a Builder is
// answered by one runtime fill (`tandem_builder_lit_fill`) that reserves the
// room and writes the repeated pattern; only a refused count or growth falls
// back to the ordinary loop. Anything else -- a non-literal argument, a literal
// wider than a machine word, a receiver that is not a plain name -- takes the
// ordinary call.
static bool try_builder_loop(IRGen *g, FnEmitter *f, Node *st) {
    Node *init = st->as.forLoop.init, *cond = st->as.forLoop.cond;
    Node *upd = st->as.forLoop.update, *body = st->as.forLoop.body;
    if (!init || !cond || !upd || !body) return false;
    if (init->kind != N_DECL || !init->as.decl.sym || !init->as.decl.init)
        return false;
    if (init->as.decl.init->kind != N_NUM) return false;
    Sym *sym = init->as.decl.sym;
    if (sym->captured) return false;
    if (cond->kind != N_BINARY) return false;
    BinOp op = cond->as.binary.op;
    if (op != OP_LT && op != OP_LE) return false;
    if (!is_loop_var_name(cond->as.binary.left, sym)) return false;
    if (!no_side_effects(cond->as.binary.right)) return false;
    if (upd->kind != N_POSTFIX || upd->as.postfix.op != OP_INC) return false;
    if (!is_loop_var_name(upd->as.postfix.arg, sym)) return false;
    Node *only = body;
    if (only->kind == N_BLOCK) {
        if (only->as.block.items.len != 1) return false;
        only = only->as.block.items.data[0];
    }
    if (only->kind != N_EXPR_STMT) return false;
    Node *call = only->as.exprStmt.expr;
    if (!call || call->kind != N_CALL || call->as.call.optional) return false;
    if (call->as.call.methodId != 0) return false;
    Node *callee = call->as.call.callee;
    if (!callee || callee->kind != N_MEMBER || !callee->as.member.prop) return false;
    if (strcmp(callee->as.member.prop, "append") != 0) return false;
    if (call->as.call.args.len != 1) return false;
    Node *recv = callee->as.member.object;
    if (!recv || recv->kind != N_NAME || !recv->as.name.sym) return false;
    if (!recv->t || recv->t->k != TY_CLASS || !recv->t->cls ||
        !recv->t->cls->isNative || strcmp(recv->t->cls->name, "Builder") != 0)
        return false;
    Node *arg = call->as.call.args.data[0];
    if (!arg || arg->kind != N_STR || !arg->as.str.value) return false;
    size_t k = arg->as.str.len;
    if (k != 1 && k != 2 && k != 4 && k != 8) return false;
    int ascii = 1;
    uint64_t bits = 0;
    for (size_t j = 0; j < k; j++) {
        unsigned char ch = (unsigned char)arg->as.str.value[j];
        if (ch >= 0x80) ascii = 0;
        bits |= (uint64_t)ch << (8 * j);
    }

    declare_storage(g, f, sym);
    Val from = emit_expr(g, f, init->as.decl.init);
    emit_stmt(g, f, init);
    Val bval = emit_expr(g, f, recv);
    Val bound = emit_expr(g, f, cond->as.binary.right);
    int inclusive = op == OP_LE ? 1 : 0;
    declare(g, "tandem_builder_lit_fill",
            "i64 (i64, i64, i64, i32, i64, i32, i32)");
    char *res = tmp(f);
    emit(f,
         "%s = call i64 @tandem_builder_lit_fill(i64 %s, i64 %s, i64 %s, "
         "i32 %d, i64 %s, i32 %d, i32 %d)",
         res, box(f, bval), box(f, from), box(f, bound), inclusive, u64s(bits),
         (int)k, ascii);
    char *fell = tmp(f);
    emit(f, "%s = icmp eq i64 %s, 0", fell, res);
    char *slow = label(f, "bbldslow");
    char *done = label(f, "bblddone");
    cond_br(f, fell, slow, done);

    label_line(f, slow);
    char *exit_slow = label(f, "forexit");
    emit_for_body(g, f, st, sym, exit_slow);
    label_line(f, exit_slow);
    br(f, done);
    label_line(f, done);
    return true;
}

// `if (x < best) best = x;` and its mirror are how the min-of-three in an
// edit-distance cell is written. Lowered as a branch the comparison mispredicts
// on the data; the same comparison turned into a bit-select of the two operand
// doubles is one conditional move. The two sides are evaluated once, in the
// order the comparison always evaluated them; the store writes the selected
// operand. Any change in the operands' meaning -- a side effect, a differing
// tree, a non-number binding -- keeps the branch.
static bool branchless_conditional_assign(IRGen *g, FnEmitter *f, Node *st) {
    if (st->as.ifs.els) return false;
    Node *then = st->as.ifs.then;
    if (then && then->kind == N_BLOCK) {
        if (then->as.block.items.len != 1) return false;
        then = then->as.block.items.data[0];
    }
    if (then && then->kind == N_EXPR_STMT) then = then->as.exprStmt.expr;
    if (!then || then->kind != N_ASSIGN || then->as.assign.compound ||
        then->as.assign.target->kind != N_NAME ||
        !then->as.assign.target->as.name.sym)
        return false;
    Sym *sym = then->as.assign.target->as.name.sym;
    if (sym->captured || sym->needsGlobal) return false;
    if (!sym->ty || sym->ty->k != TY_NUMBER) return false;
    Storage *tst = (Storage *)imap_get(&f->storages, sym->id);
    if (!tst || tst->kind != ST_ALLOCA || tst->ty != REP_DOUBLE) return false;
    Node *cond = st->as.ifs.cond;
    if (!cond || cond->kind != N_BINARY) return false;
    BinOp op = cond->as.binary.op;
    if (op != OP_LT && op != OP_GT && op != OP_LE && op != OP_GE) return false;
    Node *left = cond->as.binary.left;
    Node *right = cond->as.binary.right;
    if (!left || !right || !left->t || !right->t ||
        left->t->k != TY_NUMBER || right->t->k != TY_NUMBER)
        return false;
    if (!cmp_operand_node(left) || !cmp_operand_node(right)) return false;
    Node *value = then->as.assign.value;
    if (!value || !value->t || value->t->k != TY_NUMBER) return false;
    bool value_is_left = same_number_node(value, left);
    bool value_is_right = !value_is_left && same_number_node(value, right);
    if (!value_is_left && !value_is_right) return false;
    Node *target_node = value_is_left ? right : left;
    if (target_node->kind != N_NAME ||
        target_node->as.name.sym != sym)
        return false;

    Val lv = emit_expr(g, f, left);
    char *ld = unbox(g, f, lv, left->t, left->line, left->col);
    Val rv = emit_expr(g, f, right);
    char *rd = unbox(g, f, rv, right->t, right->line, right->col);
    char *cmp = tmp(f);
    const char *pred = op == OP_LT   ? "olt"
                       : op == OP_GT ? "ogt"
                       : op == OP_LE ? "ole"
                                     : "oge";
    emit(f, "%s = fcmp %s double %s, %s", cmp, pred, ld, rd);
    char *res = select_double(f, cmp, value_is_left ? ld : rd,
                              value_is_left ? rd : ld);
    Val out = {res, REP_DOUBLE};
    Node *target = then->as.assign.target;
    emit_store(g, f, target, out, st->line, st->col);
    return true;
}

static void emit_stmt_inner(IRGen *g, FnEmitter *f, Node *st) {
    if (f->terminated) return;
    switch (st->kind) {
        case N_EMPTY:
            return;
        case N_EXPR_STMT:
            emit_expr(g, f, st->as.exprStmt.expr);
            return;
        case N_DECL: {
            Sym *sym = st->as.decl.sym;
            declare_storage(g, f, sym);
            if (st->as.decl.init) {
                Ty *hintBefore = f->arrayHint;
                f->arrayHint = sym->ty;
                Val value = emit_expr(g, f, st->as.decl.init);
                f->arrayHint = hintBefore;
                // Captured variables keep the cell created up front, so
                // closures that captured it before this point see the
                // initialised value.
                store_sym(g, f, sym, value, st->line, st->col);
            }
            return;
        }
        case N_DESTRUCTURE:
            for (int i = 0; i < st->as.destructure.items.len; i++)
                emit_stmt(g, f, st->as.destructure.items.data[i]);
            return;
        case N_FN_DECL:
        case N_CLASS_DECL:
        case N_IFACE_DECL:
        case N_TYPE_ALIAS:
            return;
        case N_BLOCK:
            emit_stmts(g, f, &st->as.block.items);
            return;
        case N_IF: {
            if (branchless_conditional_assign(g, f, st)) return;
            char *then = label(f, "then");
            char *els = label(f, "else");
            char *end = label(f, "endif");
            char *cond = emit_cond(g, f, st->as.ifs.cond);
            cond_br(f, cond, then, st->as.ifs.els ? els : end);
            label_line(f, then);
            emit_stmt(g, f, st->as.ifs.then);
            br(f, end);
            if (st->as.ifs.els) {
                label_line(f, els);
                emit_stmt(g, f, st->as.ifs.els);
                br(f, end);
            }
            label_line(f, end);
            return;
        }
        case N_WHILE: {
            char *loop = label(f, "loop");
            char *body = label(f, "body");
            char *exit = label(f, "exit");
            int headers_before = f->nheaders;
            int wholes_before = f->nwholes;
            hoist_array_headers(g, f, st->as.whileLoop.body, NULL);
            br(f, loop);
            label_line(f, loop);
            char *cond = emit_cond(g, f, st->as.whileLoop.cond);
            cond_br(f, cond, body, exit);
            label_line(f, body);
            push_loop(f, exit, loop);
            emit_stmt(g, f, st->as.whileLoop.body);
            pop_loop(f);
            br(f, loop);
            label_line(f, exit);
            f->nheaders = headers_before;
            f->nwholes = wholes_before;
            return;
        }
        case N_DO_WHILE: {
            char *body = label(f, "dobody");
            char *test = label(f, "dotest");
            char *exit = label(f, "doexit");
            int headers_before = f->nheaders;
            int wholes_before = f->nwholes;
            hoist_array_headers(g, f, st->as.doWhile.body, NULL);
            br(f, body);
            label_line(f, body);
            push_loop(f, exit, test);
            emit_stmt(g, f, st->as.doWhile.body);
            pop_loop(f);
            br(f, test);
            label_line(f, test);
            char *cond = emit_cond(g, f, st->as.doWhile.cond);
            cond_br(f, cond, body, exit);
            label_line(f, exit);
            f->nheaders = headers_before;
            f->nwholes = wholes_before;
            return;
        }
        case N_FOR: {
            if (try_matrix_build_loop(g, f, st)) return;
            if (try_push_loop(g, f, st)) return;
            if (try_builder_loop(g, f, st)) return;
            char *exit = label(f, "forexit");
            Sym *loop_sym = NULL;
            if (st->as.forLoop.init) {
                Node *init = st->as.forLoop.init;
                if (init->kind == N_DECL && init->as.decl.sym) {
                    loop_sym = init->as.decl.sym;
                    declare_storage(g, f, loop_sym);
                }
                emit_stmt(g, f, init);
            }
            int headers_before = f->nheaders;
            int wholes_before = f->nwholes;
            int unchecked_before = f->nunchecked;
            hoist_array_headers(g, f, st->as.forLoop.body, loop_sym);
            // What a loop hoists is only defined on the arm that runs it: the
            // other side of an `if`, or the slow arm of this loop's own guard,
            // never executes those loads. A later loop that looked one up by
            // name would reference a value its block does not dominate, so the
            // list is popped where the loop ends and the lookup can only ever
            // see a header emitted in a block that dominates it.
            int strheads_before = f->nstrheads;
            int strsubs_before = f->nstrsubs;
            int strlits_before = f->nstrlits;
            int strunchecked_before = f->nstrunchecked;
            int strascii_before = f->nstrascii;
            int strbytes_before = f->nstrbytes;
            int pendbytes_before = f->npendbytes;
            int shadows_before = f->nshadows;
            hoist_string_headers(g, f, st);
            whole_var_push(f, st);
            // One test of the whole loop's range in place of one per element,
            // with the untested body behind it and the original body on the
            // other branch. See loop_guard.
            f->guard_int_sym = NULL;
            char *guard = f->versionDepth ? NULL
                                      : loop_guard(g, f, st, headers_before,
                                                    strsubs_before);
            Sym *guard_int = f->guard_int_sym;
            f->guard_int_sym = NULL;
            char *fast = guard ? label(f, "forfast") : NULL;
            char *slow = guard ? label(f, "forslow") : NULL;
            if (guard) cond_br(f, guard, fast, slow);
            if (guard) {
                label_line(f, fast);
                f->versionDepth++;
                for (int i = pendbytes_before; i < f->npendbytes; i++) {
                    char *ii = tmp(f);
                    emit(f, "%s = fptosi double %s to i64", ii,
                         f->pendbytes[i].idx_double);
                    char *pa = tmp(f);
                    emit(f, "%s = getelementptr i8, ptr %s, i64 %s", pa,
                         f->pendbytes[i].data, ii);
                    char *b = tmp(f);
                    emit(f, "%s = load i8, ptr %s, align 1", b, pa);
                    if (f->nstrbytes <
                        (int)(sizeof f->strbytes / sizeof f->strbytes[0])) {
                        f->strbytes[f->nstrbytes].index = f->pendbytes[i].index;
                        f->strbytes[f->nstrbytes].byte = b;
                        f->nstrbytes++;
                    }
                }
            }
            f->npendbytes = pendbytes_before;
            char *fast_exit = exit;
            char *int_slot = NULL;
            char *int_orig = NULL;
            if (guard && guard_int && guard_int == loop_sym && loop_sym &&
                f->nintvars < (int)(sizeof f->intvars / sizeof f->intvars[0])) {
                Storage *lst = (Storage *)imap_get(&f->storages, loop_sym->id);
                if (lst && lst->kind == ST_ALLOCA && lst->ty == REP_DOUBLE) {
                    int_slot = alloca_(f, "i64", str_fmt("iv%d", f->intvarCount++));
                    int_orig = lst->ptr;
                    char *dv = tmp(f);
                    emit(f, "%s = load double, ptr %s, align 8", dv, int_orig);
                    char *iv = tmp(f);
                    emit(f, "%s = fptosi double %s to i64", iv, dv);
                    emit(f, "store i64 %s, ptr %s, align 8", iv, int_slot);
                    f->intvars[f->nintvars].sym = loop_sym;
                    f->intvars[f->nintvars].slot = int_slot;
                    f->nintvars++;
                    fast_exit = label(f, "forintexit");
                }
            }
            emit_for_body(g, f, st, loop_sym, fast_exit);
            f->nunchecked = unchecked_before;
            f->nstrunchecked = strunchecked_before;
            f->nstrascii = strascii_before;
            f->nstrbytes = strbytes_before;
            if (guard) {
                f->versionDepth--;
                if (int_slot) {
                    label_line(f, fast_exit);
                    char *fv = tmp(f);
                    emit(f, "%s = load i64, ptr %s, align 8", fv, int_slot);
                    char *fd = tmp(f);
                    emit(f, "%s = sitofp i64 %s to double", fd, fv);
                    emit(f, "store double %s, ptr %s, align 8", fd, int_orig);
                    f->nintvars--;
                    br(f, exit);
                }
                label_line(f, slow);
                emit_for_body(g, f, st, loop_sym, exit);
            }
            label_line(f, exit);
            f->nheaders = headers_before;
            f->nwholes = wholes_before;
            f->nstrheads = strheads_before;
            f->nstrsubs = strsubs_before;
            f->nstrlits = strlits_before;
            f->nshadows = shadows_before;
            f->npendbytes = pendbytes_before;
            return;
        }
        case N_FOR_OF:
            emit_for_of(g, f, st);
            return;
        case N_SWITCH: {
            Val disc = emit_expr(g, f, st->as.switchStmt.disc);
            char *discSlot =
                alloca_(f, "i64", str_fmt("swdisc%d", f->scratchCount++));
            emit(f, "store i64 %s, ptr %s, align 8", box(f, disc), discSlot);
            char *end = label(f, "swend");
            int n = st->as.switchStmt.cases.len;
            char **labels = (char **)arena_alloc(sizeof(char *) * (size_t)(n ? n : 1));
            int defaultAt = -1;
            for (int i = 0; i < n; i++) {
                labels[i] = label(f, "case");
                if (!st->as.switchStmt.cases.data[i]->as.caseClause.test)
                    defaultAt = i;
            }
            // Dispatch in source order, like a chain of strict comparisons.
            declare(g, "tandem_strict_eq", "i1 (i64, i64)");
            for (int i = 0; i < n; i++) {
                Node *clause = st->as.switchStmt.cases.data[i];
                if (!clause->as.caseClause.test) continue;
                Val tv = emit_expr(g, f, clause->as.caseClause.test);
                char *dv = tmp(f);
                emit(f, "%s = load i64, ptr %s, align 8", dv, discSlot);
                char *eq = tmp(f);
                emit(f, "%s = call i1 @tandem_strict_eq(i64 %s, i64 %s)", eq, dv,
                     box(f, tv));
                char *next = label(f, "swnext");
                cond_br(f, eq, labels[i], next);
                label_line(f, next);
            }
            br(f, defaultAt >= 0 ? labels[defaultAt] : end);

            vec_push(f->breakLabels, end);
            vec_push(f->loopNames, (char *)"");
            for (int i = 0; i < n; i++) {
                label_line(f, labels[i]);
                NodeVec *body = &st->as.switchStmt.cases.data[i]->as.caseClause.body;
                for (int k = 0; k < body->len; k++) emit_stmt(g, f, body->data[k]);
                if (!f->terminated) br(f, i + 1 < n ? labels[i + 1] : end);
            }
            f->breakLabels.len--;
            f->loopNames.len--;
            label_line(f, end);
            return;
        }
        case N_RETURN:
            if (st->as.ret.arg) {
                Val v = emit_expr(g, f, st->as.ret.arg);
                if (f->nfinallies > 0) {
                    // A return inside try/finally: run the finally first, then
                    // resume the return (see emit_try).
                    FnFinally *fin = &f->finallies[f->nfinallies - 1];
                    emit(f, "store i64 %s, ptr %s, align 8", box(f, v), f->retvalSlot);
                    emit(f, "store i32 2, ptr %s, align 4", fin->reason);
                    br(f, fin->label);
                } else {
                    ret(f, box(f, v));
                }
            } else {
                if (f->nfinallies > 0) {
                    FnFinally *fin = &f->finallies[f->nfinallies - 1];
                    emit(f, "store i64 %s, ptr %s, align 8", u64s(V_UNDEF),
                         f->retvalSlot);
                    emit(f, "store i32 2, ptr %s, align 4", fin->reason);
                    br(f, fin->label);
                } else {
                    ret(f, u64s(V_UNDEF));
                }
            }
            return;
        case N_BREAK: {
            int target = st->as.jump.label
                             ? labelled_loop(f, st->as.jump.label, false)
                             : f->breakLabels.len - 1;
            if (target < 0)
                compile_error(st->line, st->col, "Unknown label '%s' for 'break'; declare the label on the enclosing loop, or remove it",
                              st->as.jump.label);
            FnFinally *fin = f->nfinallies > 0 ? &f->finallies[f->nfinallies - 1] : NULL;
            if (fin && target < fin->breakDepth) {
                // The finalizer resumes the innermost target only, so a label
                // would be lost on the way out.
                if (st->as.jump.label)
                    compile_error(st->line, st->col,
                                  "A labeled 'break' cannot leave a try block that has a "
                                  "'finally'; move the 'break' outside the 'try' block");
                emit(f, "store i32 3, ptr %s, align 4", fin->reason);
                br(f, fin->label);
                return;
            }
            br(f, f->breakLabels.data[target]);
            return;
        }
        case N_CONTINUE: {
            int target = st->as.jump.label
                             ? labelled_loop(f, st->as.jump.label, true)
                             : f->continueLabels.len - 1;
            if (target < 0)
                compile_error(st->line, st->col, "Unknown label '%s' for 'continue'; declare the label on the enclosing loop, or remove it",
                              st->as.jump.label);
            FnFinally *fin = f->nfinallies > 0 ? &f->finallies[f->nfinallies - 1] : NULL;
            if (fin && target < fin->continueDepth) {
                if (st->as.jump.label)
                    compile_error(st->line, st->col,
                                  "A labeled 'continue' cannot leave a try block that has a "
                                  "'finally'; move the 'continue' outside the 'try' block");
                emit(f, "store i32 4, ptr %s, align 4", fin->reason);
                br(f, fin->label);
                return;
            }
            br(f, f->continueLabels.data[target]);
            return;
        }
        case N_LABEL: {
            f->pendingLabel = st->as.label.name;
            emit_stmt(g, f, st->as.label.stmt);
            f->pendingLabel = NULL;
            return;
        }
        case N_THROW: {
            Val v = emit_expr(g, f, st->as.throwStmt.arg);
            // The report of an uncaught throw happens after the unwind, which
            // runs finally and defer bodies that move the live location: keep
            // the throw's own span here.
            emit(f, "store i32 %d, ptr @tandem_exc_line, align 4", st->line);
            emit(f, "store i32 %d, ptr @tandem_exc_col, align 4", st->col);
            if (st->mod && st->mod->path)
                emit(f, "store ptr @%s, ptr @tandem_exc_file, align 8",
                     msg_const(g, st->mod->path));
            emit(f, "store i64 %s, ptr @tandem_exception_value, align 8", box(f, v));
            emit(f, "store i32 1, ptr @tandem_exception_flag, align 4");
            emit_unwind(g, f);
            return;
        }
        case N_TRY:
            emit_try(g, f, st);
            return;
        case N_DEFER:
            // A braceless body is its own scope; emit_stmts_range handles a
            // defer that is a direct child of a block.
            emit_stmt(g, f, st->as.deferStmt.body);
            return;
        default:
            return;
    }
}

// ---- inline cache for dynamic method calls --------------------------------
//
// `obj.name(...)` where the receiver's class is not known at compile time goes
// through the runtime, which resolves the name against the receiver's class.
// That resolution is a hash and a couple of compares on every call, so each
// call site remembers the class it last saw and the method it resolved to: if
// the receiver's class is the same, the call goes straight to the method.
//
// The cache is per call site and holds one entry. A site that alternates
// between two classes misses every time and costs one extra compare, which is
// what it cost before; a site that sees one class, which is the common case,
// skips the lookup entirely.
//
// The fast path also checks that the cached method is an ordinary function and
// calls its code pointer directly, so a cached call costs a load, a compare
// and an indirect call.
// Stores boxed arguments into the scratch array the runtime takes a pointer to.
// Emitted in the blocks that call the runtime, not on the fast path that passes
// the same values in registers.
static void emit_call_arg_stores(FnEmitter *f, char *scr, char **vals, int argc) {
    for (int i = 0; i < argc; i++) {
        char *slot = tmp(f);
        emit(f, "%s = getelementptr i64, ptr %s, i64 %d", slot, scr, i);
        emit(f, "store i64 %s, ptr %s, align 8", vals[i], slot);
    }
}

typedef struct {
    char *ptr;
    char *argc;
} Argv;

static Argv emit_argv(IRGen *g, FnEmitter *f, NodeVec *args);

static Val emit_cached_obj_call(IRGen *g, FnEmitter *f, Val recv_val, const char *name,
                                NodeVec *args, int line, int col) {
    char *recv = box(f, recv_val);

    // The inline-cache path below passes arguments in six slots, so a longer
    // list cannot ride it: it used to pass the first six and drop the rest, and
    // a call `s.sum(1, 2, 3, 4, 5, 6, 7)` through an `any` receiver answered 21
    // where the same call on a typed receiver answered 28. A call this long
    // takes the argv form instead, which is the same entry every other
    // unresolved receiver uses.
    if (args->len > 6) {
        Argv wide = emit_argv(g, f, args);
        declare(g, "tandem_obj_call", "i64 (i64, ptr, i32, ptr, i32, i32)");
        char *v = tmp(f);
        emit_call_here(f, line, col);
        emit(f, "%s = call i64 @tandem_obj_call(i64 %s, ptr @%s, i32 %s, ptr %s, i32 %d, i32 %d)",
             v, recv, msg_const(g, name), wide.argc, wide.ptr, line, col);
        Val out = {v, REP_I64};
        return out;
    }

    // Arguments are needed twice: as values for the direct call, and as an
    // array for the runtime path. Only the array needs storing, and only the
    // two paths that pass it on read it, so the stores live in those blocks:
    // the fast path is a monomorphic method call in a loop, and it should not
    // write a scratch array it never reads.
    char *vals[6];
    for (int i = 0; i < 6; i++) vals[i] = u64s(V_UNDEF);
    char *scr = scratch(f, args->len);
    for (int i = 0; i < args->len && i < 6; i++) {
        Val v = emit_expr(g, f, args->data[i]);
        vals[i] = box(f, v);
    }
    int argc = args->len < 6 ? args->len : 6;
    emit_call_here(f, line, col);

    int site = g->ncallSites++;
    add_global(g, str_fmt("@ic%d_cls", site), "i64", "global", "0");
    add_global(g, str_fmt("@ic%d_fn", site), "i64", "global", "0");

    char *check = label(f, "iccheck");
    char *fast = label(f, "icfast");
    char *direct = label(f, "icdirect");
    char *viaInvoke = label(f, "icinvoke");
    char *slow = label(f, "icslow");
    char *done = label(f, "icdone");

    // The receiver is read through a pointer only after it is known to be one:
    // a host object (Math, fs, process) and a number are tagged immediates, and
    // loading their header would dereference the tag itself.
    char *hi = tmp(f);
    emit(f, "%s = lshr i64 %s, 48", hi, recv);
    char *isptr = tmp(f);
    emit(f, "%s = icmp eq i64 %s, %d", isptr, hi, (int)(TAG_PTR >> 48));
    char *tagged = label(f, "ictag");
    cond_br(f, isptr, tagged, slow);

    label_line(f, tagged);
    char *p = as_ptr(f, recv);
    char *tag = tmp(f);
    emit(f, "%s = load i32, ptr %s, align 4", tag, p);
    char *isinst = tmp(f);
    emit(f, "%s = icmp eq i32 %s, %d", isinst, tag, TAG_INST);
    cond_br(f, isinst, check, slow);

    label_line(f, check);
    char *klass_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", klass_slot, p, OFF_INST_KLASS);
    char *klass = tmp(f);
    emit(f, "%s = load i64, ptr %s, align 8", klass, klass_slot);
    char *cached = tmp(f);
    emit(f, "%s = load i64, ptr @ic%d_cls, align 8", cached, site);
    char *hit = tmp(f);
    emit(f, "%s = icmp eq i64 %s, %s", hit, klass, cached);
    cond_br(f, hit, fast, slow);

    label_line(f, fast);
    char *fnv = tmp(f);
    emit(f, "%s = load i64, ptr @ic%d_fn, align 8", fnv, site);
    char *fp = as_ptr(f, fnv);
    char *ftag = tmp(f);
    emit(f, "%s = load i32, ptr %s, align 4", ftag, fp);
    char *flags_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", flags_slot, fp, OFF_FN_FLAGS);
    char *flags = tmp(f);
    emit(f, "%s = load i32, ptr %s, align 4", flags, flags_slot);
    char *isFn = tmp(f);
    emit(f, "%s = icmp eq i32 %s, %d", isFn, ftag, TAG_FN);
    // A native method is a `TandemFn` like any builtin closure: same eight
    // arguments, `self` first. Only the three flags that change the calling
    // convention or return a generator are refused here -- FN_GEN and FN_ASYNC
    // hand back a coroutine, and FN_MEM takes an argv array instead of the six
    // slots -- and everything else calls the code pointer directly.
    char *plainFlags = tmp(f);
    emit(f, "%s = and i32 %s, %d", plainFlags, flags,
         (int)(FN_GEN | FN_ASYNC | FN_MEM));
    char *noFlags = tmp(f);
    emit(f, "%s = icmp eq i32 %s, 0", noFlags, plainFlags);
    char *plain = tmp(f);
    emit(f, "%s = and i1 %s, %s", plain, isFn, noFlags);
    cond_br(f, plain, direct, viaInvoke);

    label_line(f, direct);
    char *code_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", code_slot, fp, OFF_FN_CODE);
    char *code = tmp(f);
    emit(f, "%s = load ptr, ptr %s, align 8", code, code_slot);
    char *rdirect = tmp(f);
    emit(f,
         "%s = call i64 %s(i64 %s, i32 %d, i64 %s, i64 %s, i64 %s, i64 %s, i64 %s, i64 %s)",
         rdirect, code, recv, argc, vals[0], vals[1], vals[2], vals[3], vals[4],
         vals[5]);
    br(f, done);

    label_line(f, viaInvoke);
    emit_call_arg_stores(f, scr, vals, argc);
    declare(g, "tandem_invoke", "i64 (i64, i64, i32, ptr, i32, i32)");
    char *rinvoke = tmp(f);
    emit(f, "%s = call i64 @tandem_invoke(i64 %s, i64 %s, i32 %d, ptr %s, i32 %d, i32 %d)",
         rinvoke, recv, fnv, argc, scr, line, col);
    br(f, done);

    label_line(f, slow);
    emit_call_arg_stores(f, scr, vals, argc);
    declare(g, "tandem_obj_call_cached",
            "i64 (i64, ptr, i32, ptr, i32, i32, ptr, ptr)");
    char *rslow = tmp(f);
    emit(f,
         "%s = call i64 @tandem_obj_call_cached(i64 %s, ptr @%s, i32 %d, ptr %s, "
         "i32 %d, i32 %d, ptr @ic%d_cls, ptr @ic%d_fn)",
         rslow, recv, msg_const(g, name), argc, scr, line, col, site, site);
    br(f, done);

    label_line(f, done);
    char *phi = tmp(f);
    emit(f, "%s = phi i64 [ %s, %%%s ], [ %s, %%%s ], [ %s, %%%s ]", phi, rdirect,
         direct, rinvoke, viaInvoke, rslow, slow);
    Val out = {phi, REP_I64};
    return out;
}

static bool expr_cannot_panic(Node *e);
static bool stmt_cannot_panic(Node *st);

static bool is_num_node(Node *n) {
    return n && (n->kind == N_NUM || (n->t && n->t->k == TY_NUMBER));
}

static bool is_bool_node(Node *n) {
    return n && (n->kind == N_BOOL || (n->t && n->t->k == TY_BOOLEAN));
}

// Whether the code generated for this expression can panic. Arithmetic on two
// numbers and a subscript into a known array cannot; a call, a conversion, a
// property lookup and anything not proven here can, so they keep their span.
static bool expr_cannot_panic(Node *e) {
    if (!e) return true;
    switch (e->kind) {
        case N_NUM:
        case N_STR:
        case N_BOOL:
        case N_NULL:
        case N_UNDEF:
        case N_THIS:
            return true;
        case N_NAME:
            // A module binding is read through the namespace object, which can
            // panic; a local is a slot.
            return !(e->as.name.sym && e->as.name.sym->needsGlobal);
        case N_INDEX: {
            if (e->as.index.optional || !e->as.index.object->t) return false;
            TyKind k = e->as.index.object->t->k;
            // A character read answers `undefined` at or past the end and
            // never raises, so it has no span of its own to record.
            if (k != TY_ARRAY && k != TY_TUPLE && k != TY_STRING) return false;
            if (!is_num_node(e->as.index.index)) return false;
            return expr_cannot_panic(e->as.index.object) &&
                   expr_cannot_panic(e->as.index.index);
        }
        case N_BINARY: {
            BinOp op = e->as.binary.op;
            if (op == OP_AND || op == OP_OR || op == OP_NULLISH || op == OP_IN ||
                op == OP_ASSIGN)
                return false;
            bool cmp = op >= OP_LT && op <= OP_SNE;
            if (!is_num_node(e->as.binary.left) || !is_num_node(e->as.binary.right)) {
                bool both_bool = cmp && op != OP_LT && op != OP_GT && op != OP_LE &&
                                 op != OP_GE && is_bool_node(e->as.binary.left) &&
                                 is_bool_node(e->as.binary.right);
                // Two strings compare by length and memcmp, or -- when both are
                // subscripts -- by two byte loads: neither raises.
                Ty *lt = e->as.binary.left->t;
                Ty *rt = e->as.binary.right->t;
                bool both_str = (op == OP_EQ || op == OP_NE || op == OP_SEQ ||
                                 op == OP_SNE) &&
                                lt && rt && lt->k == TY_STRING && rt->k == TY_STRING;
                if (!both_bool && !both_str) return false;
            }
            return expr_cannot_panic(e->as.binary.left) &&
                   expr_cannot_panic(e->as.binary.right);
        }
        case N_UNARY: {
            if (e->as.unary.op != OP_NEG && e->as.unary.op != OP_NOT &&
                e->as.unary.op != OP_BNOT)
                return false;
            return is_num_node(e->as.unary.arg) && expr_cannot_panic(e->as.unary.arg);
        }
        case N_POSTFIX: {
            if (e->as.postfix.arg->kind != N_NAME) return false;
            Sym *sym = e->as.postfix.arg->as.name.sym;
            return sym && !sym->needsGlobal && is_num_node(e->as.postfix.arg);
        }
        case N_TERNARY: {
            if (!is_bool_node(e->as.ternary.cond)) return false;
            return expr_cannot_panic(e->as.ternary.cond) &&
                   expr_cannot_panic(e->as.ternary.then) &&
                   expr_cannot_panic(e->as.ternary.els);
        }
        case N_ASSIGN: {
            if (!expr_cannot_panic(e->as.assign.value)) return false;
            Node *t = e->as.assign.target;
            if (t->kind == N_NAME) {
                Sym *sym = t->as.name.sym;
                return sym && !sym->needsGlobal;
            }
            if (t->kind == N_MEMBER) {
                // A field store is a write at a fixed slot, like the read.
                if (t->as.member.optional || t->as.member.memberKind != MK_FIELD)
                    return false;
                return expr_cannot_panic(t->as.member.object);
            }
            if (t->kind == N_INDEX && !t->as.index.optional && t->as.index.object->t) {
                TyKind k = t->as.index.object->t->k;
                return (k == TY_ARRAY || k == TY_TUPLE) && is_num_node(t->as.index.index) &&
                       expr_cannot_panic(t->as.index.object) &&
                       expr_cannot_panic(t->as.index.index);
            }
            return false;
        }
        case N_MEMBER: {
            // A field read is a load at the offset the checker already resolved:
            // there is no lookup to fail. A getter, a method reference or a host
            // property runs code, and an optional access can short-circuit, so
            // those keep their span.
            if (e->as.member.optional || e->as.member.memberKind != MK_FIELD)
                return false;
            return expr_cannot_panic(e->as.member.object);
        }
        default:
            return false;
    }
}

static bool stmt_cannot_panic(Node *st) {
    if (!st) return true;
    switch (st->kind) {
        case N_EMPTY:
        case N_BREAK:
        case N_CONTINUE:
            return true;
        case N_EXPR_STMT:
            return expr_cannot_panic(st->as.exprStmt.expr);
        case N_DECL:
            return !(st->as.decl.sym && st->as.decl.sym->needsGlobal) &&
                   expr_cannot_panic(st->as.decl.init);
        case N_RETURN:
            return expr_cannot_panic(st->as.ret.arg);
        case N_BLOCK: {
            for (int i = 0; i < st->as.block.items.len; i++)
                if (!stmt_cannot_panic(st->as.block.items.data[i])) return false;
            return true;
        }
        case N_IF:
            return expr_cannot_panic(st->as.ifs.cond) &&
                   stmt_cannot_panic(st->as.ifs.then) &&
                   stmt_cannot_panic(st->as.ifs.els);
        case N_WHILE:
            return expr_cannot_panic(st->as.whileLoop.cond) &&
                   stmt_cannot_panic(st->as.whileLoop.body);
        case N_DO_WHILE:
            return expr_cannot_panic(st->as.doWhile.cond) &&
                   stmt_cannot_panic(st->as.doWhile.body);
        case N_FOR:
            return stmt_cannot_panic(st->as.forLoop.init) &&
                   expr_cannot_panic(st->as.forLoop.cond) &&
                   expr_cannot_panic(st->as.forLoop.update) &&
                   stmt_cannot_panic(st->as.forLoop.body);
        default:
            return false;
    }
}

enum {
    FACT_BAD_VAR = 1,   // the index variable is assigned or incremented
    FACT_BAD_ARR = 2,   // the array is reassigned, or written through
    FACT_BAD_CALL = 4,  // a call that is not a known-pure Math function
};

// The condition, body and step of a `for (let ...)`. Split out of the emitter
// so a loop whose range guard was hoisted can carry the same code twice: once
// with the body's subscripts unchecked and once exactly as written.
static void emit_for_body(IRGen *g, FnEmitter *f, Node *st, Sym *loop_sym,
                          char *exit) {
    char *cond = label(f, "forcond");
    char *body = label(f, "forbody");
    char *step = label(f, "forstep");
    int strlens_before = f->nstrlens;
    hoist_string_lengths(g, f, st);
    // A loop counter carried as i64 compares against its bound as an i64. The
    // bound is converted once here, in the preheader of the guarded copy; the
    // guard proved it whole and in range.
    int iv = loop_sym ? int_var_find(f, loop_sym) : -1;
    int shadows_before = f->nshadows;
    if (iv < 0) shadow_var_push(g, f, st);
    char *int_bound = NULL;
    const char *int_pred = NULL;
    char *cond_slot = NULL;
    if (iv >= 0 && st->as.forLoop.cond &&
        st->as.forLoop.cond->kind == N_BINARY &&
        st->as.forLoop.cond->as.binary.left &&
        st->as.forLoop.cond->as.binary.left->kind == N_NAME &&
        st->as.forLoop.cond->as.binary.left->as.name.sym == loop_sym) {
        Node *cn = st->as.forLoop.cond;
        bool ordered = false;
        const char *pred = int_cmp_pred(cn->as.binary.op, &ordered);
        if (pred && ordered) {
            Node *rhs = cn->as.binary.right;
            Val bv = emit_expr(g, f, rhs);
            char *bd = unbox(g, f, bv, rhs->t ? rhs->t : T_f64, rhs->line,
                             rhs->col);
            int_bound = tmp(f);
            emit(f, "%s = fptosi double %s to i64", int_bound, bd);
            int_pred = pred;
            cond_slot = f->intvars[iv].slot;
        }
    }
    // The whole-counter mirror is kept for a single-subscript loop too. Let
    // the condition read it: an integer compare is enough when the bound is
    // rounded to the integer edge the double test would have stopped at.
    if (!cond_slot && loop_sym && st->as.forLoop.cond &&
        st->as.forLoop.cond->kind == N_BINARY &&
        st->as.forLoop.cond->as.binary.left &&
        st->as.forLoop.cond->as.binary.left->kind == N_NAME &&
        st->as.forLoop.cond->as.binary.left->as.name.sym == loop_sym) {
        int si = -1;
        for (int i = f->nshadows - 1; i >= 0; i--)
            if (f->shadows[i].sym == loop_sym) { si = i; break; }
        Node *cn = st->as.forLoop.cond;
        bool ordered = false;
        const char *pred = int_cmp_pred(cn->as.binary.op, &ordered);
        Node *rhs = cn->as.binary.right;
        bool fixed_bound = false;
        if (rhs && rhs->kind == N_NUM) fixed_bound = true;
        if (rhs && rhs->kind == N_NAME && rhs->as.name.sym &&
            !rhs->as.name.sym->captured && !rhs->as.name.sym->needsGlobal) {
            unsigned bf = 0;
            scan_fact(st->as.forLoop.body, rhs->as.name.sym, NULL, &bf);
            if (!(bf & (FACT_BAD_VAR | FACT_BAD_CALL))) fixed_bound = true;
        }
        if (si >= 0 && pred && ordered && fixed_bound) {
            Val bv = emit_expr(g, f, rhs);
            char *bd = unbox(g, f, bv, rhs->t ? rhs->t : T_f64, rhs->line,
                             rhs->col);
            declare(g, "llvm.ceil.f64", "double (double)");
            declare(g, "llvm.floor.f64", "double (double)");
            char *rounded = tmp(f);
            emit(f, "%s = call double @llvm.%s.f64(double %s)", rounded,
                 strcmp(pred, "slt") == 0 ? "ceil" : "floor", bd);
            char *ib = tmp(f);
            emit(f, "%s = fptosi double %s to i64", ib, rounded);
            char *hi = tmp(f);
            emit(f, "%s = fcmp ogt double %s, %s", hi, bd,
                 double_lit(9000000000000000000.0));
            char *lo = tmp(f);
            emit(f, "%s = fcmp olt double %s, %s", lo, bd,
                 double_lit(-9000000000000000000.0));
            char *ord = tmp(f);
            emit(f, "%s = fcmp ord double %s, %s", ord, bd, bd);
            char *v1 = tmp(f);
            emit(f, "%s = select i1 %s, i64 9223372036854775807, i64 %s", v1,
                 hi, ib);
            char *v2 = tmp(f);
            emit(f, "%s = select i1 %s, i64 -9223372036854775808, i64 %s", v2,
                 lo, v1);
            int_bound = tmp(f);
            emit(f, "%s = select i1 %s, i64 %s, i64 -9223372036854775808",
                 int_bound, ord, v2);
            int_pred = pred;
            cond_slot = f->shadows[si].slot;
            f->shadows[si].used = 1;
        }
    }
    br(f, cond);
    label_line(f, cond);
    if (st->as.forLoop.cond) {
        char *c;
        if (cond_slot) {
            char *jv = tmp(f);
            emit(f, "%s = load i64, ptr %s, align 8", jv, cond_slot);
            c = tmp(f);
            emit(f, "%s = icmp %s i64 %s, %s", c, int_pred, jv, int_bound);
        } else {
            c = emit_cond(g, f, st->as.forLoop.cond);
        }
        cond_br(f, c, body, exit);
    } else {
        br(f, body);
    }
    label_line(f, body);
    push_loop(f, exit, step);
    int facts_before = f->nfacts;
    index_fact_push(g, f, st);
    emit_stmt(g, f, st->as.forLoop.body);
    f->nfacts = facts_before;
    pop_loop(f);
    br(f, step);
    label_line(f, step);
    // A fresh binding for the update, so closures created in the body keep the
    // value their iteration started with.
    if (loop_sym && loop_sym->captured) {
        Val current = read_sym(g, f, loop_sym);
        new_cell(g, f, loop_sym, current);
    }
    if (st->as.forLoop.update) emit_expr(g, f, st->as.forLoop.update);
    if (loop_sym) shadow_step(g, f, loop_sym);
    f->nshadows = shadows_before;
    f->nstrlens = strlens_before;
    br(f, cond);
}

static void emit_stmt(IRGen *g, FnEmitter *f, Node *st) {
    DEPTH_GUARD(st->line, st->col);
    // emit_stmt_inner ignores statements after a terminator; the span store
    // has to be skipped with them or it would land in a closed block.
    //
    // The span is written before the statements that can call, because every
    // observation of it is at a call: `tandem_frame_push` snapshots it when a
    // function is entered (so the frame names the call site), and a runtime
    // panic with no span argument of its own reads it. A statement that cannot
    // call is also a statement whose failure already carries its own line and
    // column: `tandem_index_*`, `tandem_member_*` and the assignment stores are
    // all handed the span as immediates. In a hot loop the store is a write to
    // memory the optimiser cannot see through, and it pins every load around
    // it. So: anything that starts panicking *without* a call and without an
    // explicit span has to widen `expr_cannot_panic` back, or it will report
    // the previous statement's line.
    if (!f->terminated && !f->quiet_body && !stmt_cannot_panic(st))
        emit_here(f, st->line, st->col);
    emit_stmt_inner(g, f, st);
    DEPTH_LEAVE();
}

// ---- expressions ---------------------------------------------------------

static void type_error(IRGen *g, FnEmitter *f, Node *e, const char *boxed) {
    int index = ann_table_intern(&g->a->anns, e->as.check.ann);
    declare(g, "tandem_type_error", "void (ptr, i64, i32, i32, i32)");
    emit(f, "call void @tandem_type_error(ptr @%s, i64 %s, i32 %d, i32 %d, i32 %d)",
         msg_const(g, e->as.check.what), boxed, index, e->line, e->col);
}

// A union's member references are stored as one contiguous block, so every
// member must already be in the table when the union is interned; otherwise
// interning a missing member appends its node inside that block. Intern the
// members first, deepest first.
static void intern_union_members(AnnTable *t, TypeAnn *ann) {
    if (!ann || ann->kind != ANN_UNION) return;
    for (int i = 0; i < ann->as.uni.n; i++)
        intern_union_members(t, ann->as.uni.options[i]);
    for (int i = 0; i < ann->as.uni.n; i++)
        ann_table_intern(t, ann->as.uni.options[i]);
}

static char *emit_check(IRGen *g, FnEmitter *f, Node *e, char *boxed) {
    TypeAnn *ann = e->as.check.ann;
    if (ann->kind == ANN_PRIM && ann->as.prim == PRIM_F64) {
        char *ok = label(f, "numok");
        char *bad = label(f, "numbad");
        char *hi = tmp(f);
        emit(f, "%s = lshr i64 %s, 48", hi, boxed);
        char *sub = tmp(f);
        emit(f, "%s = add i64 %s, %s", sub, hi, u64s(TAG_BIAS));
        char *is_num = tmp(f);
        emit(f, "%s = icmp ugt i64 %s, 3", is_num, sub);
        cond_br(f, is_num, ok, bad);
        label_line(f, bad);
        type_error(g, f, e, boxed);
        unreachable_(f);
        label_line(f, ok);
        return boxed;
    }

    intern_union_members(&g->a->anns, ann);
    int index = ann_table_intern(&g->a->anns, ann);
    char *ok = label(f, "chkok");
    char *bad = label(f, "chkbad");
    declare(g, "tandem_is", "i1 (i64, i32)");
    char *pass = tmp(f);
    emit(f, "%s = call i1 @tandem_is(i64 %s, i32 %d)", pass, boxed, index);
    cond_br(f, pass, ok, bad);
    label_line(f, bad);
    type_error(g, f, e, boxed);
    unreachable_(f);
    label_line(f, ok);
    return boxed;
}

// An array the compiler can prove holds numbers only. Its payload is flagged so
// the collector skips it, and every write site that cannot prove the same
// clears the flag -- see the enumeration in the commit that added this.
static bool numbers_array(Ty *t) {
    return t && t->k == TY_ARRAY && t->elem && t->elem->k == TY_NUMBER;
}

// Whether a store through this receiver could land in a payload the compiler
// flagged as numbers. It can only if the element type could be `number`: a
// `string[]` or an object array was never flagged and never will be, so the
// store needs no clearing. Anything the checker could not pin down -- `any`, a
// union that includes number, a type parameter, a type we do not know -- is
// cleared, because a missed clear is a use-after-free and an extra clear is one
// store.
static bool array_may_be_numbers(Ty *t) {
    if (!t || t->k != TY_ARRAY || !t->elem) return true;
    Ty *elem = t->elem;
    if (elem->k == TY_NUMBER) return false;
    if (elem->k == TY_UNKNOWN || elem->k == TY_PARAM) return true;
    if (elem->k == TY_UNION) {
        for (int i = 0; i < elem->noptions; i++)
            if (elem->options[i] && elem->options[i]->k == TY_NUMBER) return true;
        return false;
    }
    return false;
}

static Val emit_array(IRGen *g, FnEmitter *f, Node *e) {
    NodeVec *elements = &e->as.block.items;
    bool numbers = numbers_array(e->t) || numbers_array(f->arrayHint);
    declare(g, numbers ? "tandem_array_new_numbers" : "tandem_array_new",
            g_wasm_target ? "i64 (i32)" : "i64 (i64)");
    bool has_spread = false;
    for (int i = 0; i < elements->len; i++) {
        if (elements->data[i]->kind == N_SPREAD) has_spread = true;
    }
    char *arr = tmp(f);
    int cap = elements->len > 4 ? elements->len : 4;
    if (elements->len == 0 && numbers) cap = 16;
    emit(f, g_wasm_target ? "%s = call i64 @%s(i32 %d)" : "%s = call i64 @%s(i64 %d)", arr,
         numbers ? "tandem_array_new_numbers" : "tandem_array_new", cap);

    if (has_spread) {
        declare(g, "tandem_array_push", "void (i64, i64)");
        declare(g, "tandem_iter_begin", "i64 (i64, i32, i32)");
        declare(g, "tandem_iter_step", "i64 (i64)");
        for (int i = 0; i < elements->len; i++) {
            Node *el = elements->data[i];
            if (el->kind != N_SPREAD) {
                Val v = emit_expr(g, f, el);
                emit(f, "call void @tandem_array_push(i64 %s, i64 %s)", arr, box(f, v));
                continue;
            }
            Val src = emit_expr(g, f, el->as.spread.arg);
            char *state = tmp(f);
            emit(f, "%s = call i64 @tandem_iter_begin(i64 %s, i32 %d, i32 %d)", state,
                 box(f, src), el->line, el->col);
            char *loop = label(f, "spread");
            char *body = label(f, "spreadbody");
            char *done = label(f, "spreaddone");
            br(f, loop);
            label_line(f, loop);
            char *item = tmp(f);
            emit(f, "%s = call i64 @tandem_iter_step(i64 %s)", item, state);
            char *d = emit_iter_done(f, state);
            cond_br(f, d, done, body);
            label_line(f, body);
            emit(f, "call void @tandem_array_push(i64 %s, i64 %s)", arr, item);
            br(f, loop);
            label_line(f, done);
        }
        Val out = {arr, REP_I64};
        return out;
    }

    char *obj = tmp(f);
    emit(f, "%s = inttoptr i64 %s to ptr", obj, ptr_of(f, arr));
    char *data_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", data_slot, obj, OFF_ARR_DATA);
    char *data = tmp(f);
    emit(f, "%s = load ptr, ptr %s, align 8", data, data_slot);
    for (int i = 0; i < elements->len; i++) {
        Val value = emit_expr(g, f, elements->data[i]);
        char *slot = tmp(f);
        emit(f, "%s = getelementptr i64, ptr %s, i64 %d", slot, data, i);
        emit(f, "store i64 %s, ptr %s, align 8", box(f, value), slot);
    }
    char *len_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", len_slot, obj, OFF_ARR_LEN);
    emit(f, "store i32 %d, ptr %s, align 4", elements->len, len_slot);
    // These stores go straight into the payload, so nothing else tells the
    // buffer what it holds: tandem_array_new starts it saying every element is
    // a string, and only these elements can make that false. A literal whose
    // elements are all strings leaves the flag alone; one with anything else
    // forgets it, which is what `["a", 1, true, "b"]` was missing when the join
    // read element 1 as a string.
    bool all_strings = true;
    for (int i = 0; i < elements->len; i++)
        if (!is_string_expr(elements->data[i])) all_strings = false;
    if (!numbers && !all_strings) {
        declare(g, "tandem_array_forget_strings", "void (i64)");
        emit(f, "call void @tandem_array_forget_strings(i64 %s)", arr);
    }
    Val out = {arr, REP_I64};
    return out;
}


static Argv emit_argv(IRGen *g, FnEmitter *f, NodeVec *args) {
    bool has_spread = false;
    for (int i = 0; i < args->len; i++) {
        if (args->data[i]->kind == N_SPREAD) has_spread = true;
    }
    Argv out;
    if (!has_spread) {
        char *scr = scratch(f, args->len);
        for (int i = 0; i < args->len; i++) {
            Val v = emit_expr(g, f, args->data[i]);
            char *slot = tmp(f);
            emit(f, "%s = getelementptr i64, ptr %s, i64 %d", slot, scr, i);
            emit(f, "store i64 %s, ptr %s, align 8", box(f, v), slot);
        }
        out.ptr = scr;
        out.argc = str_fmt("%d", args->len);
        return out;
    }

    // Dynamic argument list: build a temporary array, then use its storage.
    declare(g, "tandem_array_new", g_wasm_target ? "i64 (i32)" : "i64 (i64)");
    declare(g, "tandem_array_push", "void (i64, i64)");
    declare(g, "tandem_iter_begin", "i64 (i64, i32, i32)");
    declare(g, "tandem_iter_step", "i64 (i64)");
    int cap = args->len * 2 > 8 ? args->len * 2 : 8;
    char *arr = tmp(f);
    emit(f, g_wasm_target ? "%s = call i64 @tandem_array_new(i32 %d)"
                          : "%s = call i64 @tandem_array_new(i64 %d)", arr, cap);
    for (int i = 0; i < args->len; i++) {
        Node *arg = args->data[i];
        if (arg->kind != N_SPREAD) {
            Val v = emit_expr(g, f, arg);
            emit(f, "call void @tandem_array_push(i64 %s, i64 %s)", arr, box(f, v));
            continue;
        }
        Val src = emit_expr(g, f, arg->as.spread.arg);
        char *state = tmp(f);
        emit(f, "%s = call i64 @tandem_iter_begin(i64 %s, i32 %d, i32 %d)", state,
             box(f, src), arg->line, arg->col);
        char *loop = label(f, "spread");
        char *body = label(f, "spreadbody");
        char *done = label(f, "spreaddone");
        br(f, loop);
        label_line(f, loop);
        char *item = tmp(f);
        emit(f, "%s = call i64 @tandem_iter_step(i64 %s)", item, state);
        char *d = emit_iter_done(f, state);
        cond_br(f, d, done, body);
        label_line(f, body);
        emit(f, "call void @tandem_array_push(i64 %s, i64 %s)", arr, item);
        br(f, loop);
        label_line(f, done);
    }
    char *obj = tmp(f);
    emit(f, "%s = inttoptr i64 %s to ptr", obj, ptr_of(f, arr));
    char *len_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", len_slot, obj, OFF_ARR_LEN);
    char *len = tmp(f);
    emit(f, "%s = load i32, ptr %s, align 4", len, len_slot);
    char *data_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", data_slot, obj, OFF_ARR_DATA);
    char *data = tmp(f);
    emit(f, "%s = load ptr, ptr %s, align 8", data, data_slot);
    out.ptr = data;
    out.argc = len;
    return out;
}

// A direct call to a function the compiler can see. `self` is the closure for
// plain functions and the receiver for class methods; `argvals` are boxed.
static char *emit_call_values(IRGen *g, FnEmitter *f, FnNode *fn, const char *self,
                              char **argvals, int argc, bool method_self) {
    FnInfo *info = fn->info;
    char *v = tmp(f);
    if (info->isMem) {
        int slots = argc > 0 ? argc : 1;
        char *scr = scratch(f, slots);
        for (int i = 0; i < argc; i++) {
            char *slot = tmp(f);
            emit(f, "%s = getelementptr i64, ptr %s, i64 %d", slot, scr, i);
            emit(f, "store i64 %s, ptr %s, align 8", argvals[i], slot);
        }
        emit(f, "%s = call i64 @t_fn_%d(i64 %s, i32 %d, ptr %s)", v, info->id, self,
             argc, scr);
        return v;
    }
    char *vals[6];
    for (int i = 0; i < 6; i++) vals[i] = i < argc ? argvals[i] : u64s(V_UNDEF);
    Buf joined;
    buf_init(&joined);
    for (int i = 0; i < 6; i++) {
        if (i) buf_str(&joined, ", ");
        buf_printf(&joined, "i64 %s", vals[i]);
    }
    if (fn->isGenerator || fn->isAsync) {
        // Generators and async functions run on their own stack. A method's
        // closure lives in its class's method table, so look it up there.
        const char *plain = fn->isGenerator ? "tandem_coro_new" : "tandem_async_new";
        const char *method = fn->isGenerator ? "tandem_coro_newm" : "tandem_async_newm";
        if (method_self) {
            declare(g, "tandem_obj_method", "i64 (i64, ptr)");
            char *fnv = tmp(f);
            emit(f, "%s = call i64 @tandem_obj_method(i64 %s, ptr @%s)", fnv, self,
                 msg_const(g, fn->name ? fn->name : ""));
            declare(g, method, "i64 (i64, i64, i32, i64, i64, i64, i64, i64, i64)");
            emit(f, "%s = call i64 @%s(i64 %s, i64 %s, i32 %d, %s)", v, method, self, fnv,
                 argc, joined.data);
        } else {
            declare(g, plain, "i64 (i64, i32, i64, i64, i64, i64, i64, i64)");
            emit(f, "%s = call i64 @%s(i64 %s, i32 %d, %s)", v, plain, self, argc,
                 joined.data);
        }
    } else {
        emit(f, "%s = call i64 @t_fn_%d(i64 %s, i32 %d, %s)", v, info->id, self, argc,
             joined.data);
    }
    free(joined.data);
    return v;
}

// The truthiness test a filter's arrow result is judged by, emitted inline so
// a loop over a million elements does not call into the runtime per element.
// The rules are the runtime's: a number is true when non-zero and not NaN, an
// immediate when it is true or a host tag, a string when non-empty, and any
// other object is true.
static char *emit_truthy_value(IRGen *g, FnEmitter *f, char *v) {
    char *num = label(f, "trnum");
    char *imm = label(f, "trimm");
    char *ptr = label(f, "trptr");
    char *str = label(f, "trstr");
    char *ptrtrue = label(f, "trptrtrue");
    char *done = label(f, "trdone");
    char *hi = tmp(f);
    emit(f, "%s = lshr i64 %s, 48", hi, v);
    char *isimm = tmp(f);
    emit(f, "%s = icmp eq i64 %s, %s", isimm, hi, u64s(0x7FF9ULL));
    char *checkptr = label(f, "trcheckptr");
    cond_br(f, isimm, imm, checkptr);

    label_line(f, checkptr);
    char *isptr = tmp(f);
    emit(f, "%s = icmp eq i64 %s, %s", isptr, hi, u64s(0x7FFAULL));
    char *checkshort = label(f, "trcheckshort");
    cond_br(f, isptr, ptr, checkshort);

    label_line(f, checkshort);
    char *issh1 = tmp(f);
    emit(f, "%s = icmp eq i64 %s, %s", issh1, hi, u64s(SSTR_TAG));
    char *issh2 = tmp(f);
    emit(f, "%s = icmp eq i64 %s, %s", issh2, hi, u64s(SSTR_TAG6));
    char *isshort = tmp(f);
    emit(f, "%s = or i1 %s, %s", isshort, issh1, issh2);
    cond_br(f, isshort, str, num);

    label_line(f, num);
    char *d = tmp(f);
    emit(f, "%s = bitcast i64 %s to double", d, v);
    char *nz = tmp(f);
    emit(f, "%s = fcmp une double %s, %s", nz, d, double_lit(0.0));
    char *ord = tmp(f);
    emit(f, "%s = fcmp ord double %s, %s", ord, d, d);
    char *tn = tmp(f);
    emit(f, "%s = and i1 %s, %s", tn, nz, ord);
    char *num_block = f->current;
    br(f, done);

    label_line(f, imm);
    char *code = tmp(f);
    emit(f, "%s = and i64 %s, %s", code, v, u64s(MASK48));
    char *c1 = tmp(f);
    emit(f, "%s = icmp eq i64 %s, 1", c1, code);
    char *c16 = tmp(f);
    emit(f, "%s = icmp uge i64 %s, 16", c16, code);
    char *ti = tmp(f);
    emit(f, "%s = or i1 %s, %s", ti, c1, c16);
    char *imm_block = f->current;
    br(f, done);

    label_line(f, ptr);
    char *pp = tmp(f);
    emit(f, "%s = and i64 %s, %s", pp, v, u64s(MASK48));
    char *objp = tmp(f);
    emit(f, "%s = inttoptr i64 %s to ptr", objp, pp);
    char *tag = tmp(f);
    emit(f, "%s = load i32, ptr %s, align 4", tag, objp);
    char *isstr = tmp(f);
    emit(f, "%s = icmp eq i32 %s, 1", isstr, tag);
    char *strlabel = label(f, "trheapstr");
    cond_br(f, isstr, strlabel, ptrtrue);

    label_line(f, ptrtrue);
    char *pb = f->current;
    br(f, done);

    label_line(f, strlabel);
    char *lenslot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", lenslot, objp, OFF_STR_LEN);
    char *slen = tmp(f);
    emit(f, "%s = load i32, ptr %s, align 4", slen, lenslot);
    char *hts = tmp(f);
    emit(f, "%s = icmp ne i32 %s, 0", hts, slen);
    char *heap_block = f->current;
    br(f, done);

    label_line(f, str);
    char *nib = tmp(f);
    emit(f, "%s = lshr i64 %s, 45", nib, v);
    char *nlen = tmp(f);
    emit(f, "%s = and i64 %s, 7", nlen, nib);
    char *sts = tmp(f);
    emit(f, "%s = icmp ne i64 %s, 0", sts, nlen);
    char *short_block = f->current;
    br(f, done);

    label_line(f, done);
    char *phi = tmp(f);
    emit(f, "%s = phi i1 [ %s, %%%s ], [ %s, %%%s ], [ true, %%%s ], [ %s, %%%s ], [ %s, %%%s ]",
         phi, tn, num_block, ti, imm_block, pb, hts, heap_block, sts, short_block);
    return phi;
}

// `xs.map(x => ...)`: the arrow is written at the call site, captures nothing
// and takes the element alone, so the loop `M_ARR_MAP` runs in the runtime is
// emitted here and each element goes straight into the function the arrow
// compiles to, instead of through a closure value and the method switch on
// every element. Everything else -- a callback held in a variable, a closure
// that captures, a non-function, a callback that reads the index -- keeps the
// arm below, because `call3` is what carries a captured environment and what
// raises the type error for a value that cannot be called.
//
// The all-strings flag the join reads is maintained the way `M_ARR_MAP`
// maintains it: the result says every element is a string only when the
// receiver did and every element produced one.
static Val emit_array_map_arrow(IRGen *g, FnEmitter *f, Node *e, char *recv,
                                FnNode *cb) {
    // The arrow is called by name here and no closure value is built for it,
    // so the body is queued for emission the way make_closure queues it.
    if (!cb->info->emitted) {
        cb->info->emitted = true;
        emit_function(g, cb, str_fmt("t_fn_%d", cb->info->id));
    }
    cb->info->alwaysInline = true;
    char *arr = as_ptr(f, recv);
    char *len_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", len_slot, arr, OFF_ARR_LEN);
    char *len = tmp(f);
    emit(f, "%s = load i32, ptr %s, align 4", len, len_slot);
    char *data_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", data_slot, arr, OFF_ARR_DATA);
    char *data = tmp(f);
    emit(f, "%s = load ptr, ptr %s, align 8", data, data_slot);

    declare(g, "tandem_array_new", g_wasm_target ? "i64 (i32)" : "i64 (i64)");
    declare(g, "tandem_array_all_strings", "i1 (i64)");
    declare(g, "tandem_array_set_all_strings", "void (i64, i1)");
    char *len64 = tmp(f);
    emit(f, "%s = zext i32 %s to i64", len64, len);
    char *out = tmp(f);
    if (g_wasm_target) {
        emit(f, "%s = call i64 @tandem_array_new(i32 %s)", out, len);
    } else {
        emit(f, "%s = call i64 @tandem_array_new(i64 %s)", out, len64);
    }
    char *o = as_ptr(f, out);
    char *odata_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", odata_slot, o, OFF_ARR_DATA);
    char *odata = tmp(f);
    emit(f, "%s = load ptr, ptr %s, align 8", odata, odata_slot);

    char *src_all = tmp(f);
    emit(f, "%s = call i1 @tandem_array_all_strings(i64 %s)", src_all, recv);
    char *nonempty = tmp(f);
    emit(f, "%s = icmp sgt i32 %s, 0", nonempty, len);
    char *strings0 = tmp(f);
    emit(f, "%s = and i1 %s, %s", strings0, src_all, nonempty);

    // The counter and the flag live in the frame: a loop with a phi for each
    // would need both incoming labels named, and neither is known here.
    char *slots = scratch(f, 2);
    char *islot = tmp(f);
    emit(f, "%s = getelementptr i64, ptr %s, i64 0", islot, slots);
    emit(f, "store i64 0, ptr %s, align 8", islot);
    char *fslot = tmp(f);
    emit(f, "%s = getelementptr i64, ptr %s, i64 1", fslot, slots);
    char *f0 = tmp(f);
    emit(f, "%s = zext i1 %s to i64", f0, strings0);
    emit(f, "store i64 %s, ptr %s, align 8", f0, fslot);

    char *pre = label(f, "maparrow");
    char *body = label(f, "maparrowbody");
    char *done = label(f, "maparrowdone");
    emit_call_here(f, e->line, e->col);
    br(f, pre);

    label_line(f, pre);
    char *i = tmp(f);
    emit(f, "%s = load i64, ptr %s, align 8", i, islot);
    char *more = tmp(f);
    emit(f, "%s = icmp slt i64 %s, %s", more, i, len64);
    cond_br(f, more, body, done);

    label_line(f, body);
    char *slot = tmp(f);
    emit(f, "%s = getelementptr i64, ptr %s, i64 %s", slot, data, i);
    char *item = tmp(f);
    emit(f, "%s = load i64, ptr %s, align 8", item, slot);
    char *argvals[1] = {item};
    char *v = emit_call_values(g, f, cb, u64s(V_UNDEF), argvals, 1, false);
    emit_exception_check(g, f);
    char *oslot = tmp(f);
    emit(f, "%s = getelementptr i64, ptr %s, i64 %s", oslot, odata, i);
    emit(f, "store i64 %s, ptr %s, align 8", v, oslot);
    char *flaglbl = label(f, "maparrowflag");
    char *skipflag = label(f, "maparrowskip");
    cond_br(f, strings0, flaglbl, skipflag);

    label_line(f, flaglbl);
    char *shift = tmp(f);
    emit(f, "%s = lshr i64 %s, 48", shift, v);
    char *isstr = tmp(f);
    emit(f, "%s = icmp eq i64 %s, %s", isstr, shift, u64s(0x7FFAULL));
    char *issh1 = tmp(f);
    emit(f, "%s = icmp eq i64 %s, %s", issh1, shift, u64s(SSTR_TAG));
    char *issh2 = tmp(f);
    emit(f, "%s = icmp eq i64 %s, %s", issh2, shift, u64s(SSTR_TAG6));
    char *sany = tmp(f);
    emit(f, "%s = or i1 %s, %s", sany, issh1, issh2);
    char *allstr = tmp(f);
    emit(f, "%s = or i1 %s, %s", allstr, isstr, sany);
    isstr = allstr;
    char *fold = tmp(f);
    emit(f, "%s = load i64, ptr %s, align 8", fold, fslot);
    char *fare = tmp(f);
    emit(f, "%s = and i64 %s, 1", fare, fold);
    char *fok = tmp(f);
    emit(f, "%s = icmp ne i64 %s, 0", fok, fare);
    char *fnew = tmp(f);
    emit(f, "%s = and i1 %s, %s", fnew, fok, isstr);
    char *fnew64 = tmp(f);
    emit(f, "%s = zext i1 %s to i64", fnew64, fnew);
    emit(f, "store i64 %s, ptr %s, align 8", fnew64, fslot);
    br(f, skipflag);

    label_line(f, skipflag);
    char *inext = tmp(f);
    emit(f, "%s = add i64 %s, 1", inext, i);
    emit(f, "store i64 %s, ptr %s, align 8", inext, islot);
    br(f, pre);

    label_line(f, done);
    char *olen_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", olen_slot, o, OFF_ARR_LEN);
    emit(f, "store i32 %s, ptr %s, align 4", len, olen_slot);
    char *ffin = tmp(f);
    emit(f, "%s = load i64, ptr %s, align 8", ffin, fslot);
    char *ffinb = tmp(f);
    emit(f, "%s = icmp ne i64 %s, 0", ffinb, ffin);
    emit_call_here(f, e->line, e->col);
    emit(f, "call void @tandem_array_set_all_strings(i64 %s, i1 %s)", out, ffinb);
    Val result = {out, REP_I64};
    return result;
}

// `xs.filter(x => ...)`: the same call-site arrow arm as map, emitted so the
// element goes straight into the function the arrow compiles to instead of
// through a closure value and the method switch on every element. A filter
// moves the receiver's elements rather than producing new ones, so the result
// is all strings exactly when the receiver was and at least one element was
// kept -- the rule `M_ARR_FILTER` states.
static Val emit_array_filter_arrow(IRGen *g, FnEmitter *f, Node *e, char *recv,
                                   FnNode *cb) {
    if (!cb->info->emitted) {
        cb->info->emitted = true;
        emit_function(g, cb, str_fmt("t_fn_%d", cb->info->id));
    }
    cb->info->alwaysInline = true;
    char *arr = as_ptr(f, recv);
    char *len_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", len_slot, arr, OFF_ARR_LEN);
    char *len = tmp(f);
    emit(f, "%s = load i32, ptr %s, align 4", len, len_slot);
    char *data_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", data_slot, arr, OFF_ARR_DATA);
    char *data = tmp(f);
    emit(f, "%s = load ptr, ptr %s, align 8", data, data_slot);

    declare(g, "tandem_array_new", g_wasm_target ? "i64 (i32)" : "i64 (i64)");
    char *len64 = tmp(f);
    emit(f, "%s = zext i32 %s to i64", len64, len);
    char *out = tmp(f);
    if (g_wasm_target) {
        emit(f, "%s = call i64 @tandem_array_new(i32 %s)", out, len);
    } else {
        emit(f, "%s = call i64 @tandem_array_new(i64 %s)", out, len64);
    }
    char *o = as_ptr(f, out);
    char *odata_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", odata_slot, o, OFF_ARR_DATA);
    char *odata = tmp(f);
    emit(f, "%s = load ptr, ptr %s, align 8", odata, odata_slot);
    declare(g, "tandem_array_all_strings", "i1 (i64)");
    char *src_all = tmp(f);
    emit(f, "%s = call i1 @tandem_array_all_strings(i64 %s)", src_all, recv);
    char *nonempty = tmp(f);
    emit(f, "%s = icmp sgt i32 %s, 0", nonempty, len);
    char *strings0 = tmp(f);
    emit(f, "%s = and i1 %s, %s", strings0, src_all, nonempty);

    char *slots = scratch(f, 2);
    char *islot = tmp(f);
    emit(f, "%s = getelementptr i64, ptr %s, i64 0", islot, slots);
    emit(f, "store i64 0, ptr %s, align 8", islot);
    char *kslot = tmp(f);
    emit(f, "%s = getelementptr i64, ptr %s, i64 1", kslot, slots);
    emit(f, "store i64 0, ptr %s, align 8", kslot);

    char *pre = label(f, "filtarrow");
    char *body = label(f, "filtarrowbody");
    char *keep = label(f, "filtarrowkeep");
    char *next = label(f, "filtarrownext");
    char *done = label(f, "filtarrowdone");
    emit_call_here(f, e->line, e->col);
    br(f, pre);

    label_line(f, pre);
    char *i = tmp(f);
    emit(f, "%s = load i64, ptr %s, align 8", i, islot);
    char *more = tmp(f);
    emit(f, "%s = icmp slt i64 %s, %s", more, i, len64);
    cond_br(f, more, body, done);

    label_line(f, body);
    char *slot = tmp(f);
    emit(f, "%s = getelementptr i64, ptr %s, i64 %s", slot, data, i);
    char *item = tmp(f);
    emit(f, "%s = load i64, ptr %s, align 8", item, slot);
    char *argvals[1] = {item};
    char *v = emit_call_values(g, f, cb, u64s(V_UNDEF), argvals, 1, false);
    emit_exception_check(g, f);
    char *tr = emit_truthy_value(g, f, v);
    cond_br(f, tr, keep, next);

    label_line(f, keep);
    char *k = tmp(f);
    emit(f, "%s = load i64, ptr %s, align 8", k, kslot);
    char *oslot = tmp(f);
    emit(f, "%s = getelementptr i64, ptr %s, i64 %s", oslot, odata, k);
    emit(f, "store i64 %s, ptr %s, align 8", item, oslot);
    char *knext = tmp(f);
    emit(f, "%s = add i64 %s, 1", knext, k);
    emit(f, "store i64 %s, ptr %s, align 8", knext, kslot);
    br(f, next);

    label_line(f, next);
    char *inext = tmp(f);
    emit(f, "%s = add i64 %s, 1", inext, i);
    emit(f, "store i64 %s, ptr %s, align 8", inext, islot);
    br(f, pre);

    label_line(f, done);
    char *kfin = tmp(f);
    emit(f, "%s = load i64, ptr %s, align 8", kfin, kslot);
    char *kfin32 = tmp(f);
    emit(f, "%s = trunc i64 %s to i32", kfin32, kfin);
    char *olen_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", olen_slot, o, OFF_ARR_LEN);
    emit(f, "store i32 %s, ptr %s, align 4", kfin32, olen_slot);
    char *kept = tmp(f);
    emit(f, "%s = icmp sgt i64 %s, 0", kept, kfin);
    char *ffin = tmp(f);
    emit(f, "%s = and i1 %s, %s", ffin, strings0, kept);
    declare(g, "tandem_array_set_all_strings", "void (i64, i1)");
    emit_call_here(f, e->line, e->col);
    emit(f, "call void @tandem_array_set_all_strings(i64 %s, i1 %s)", out, ffin);
    Val result = {out, REP_I64};
    return result;
}
// ---- the extern surface --------------------------------------------------
//
// A call into C is emitted as a real C ABI call: the arguments are converted
// from Tandem values into the machine types the declaration names, and the
// result is converted back. Nothing here is boxed on the C side, so a call in
// a loop costs its conversions and the call itself, nothing else.

static const char *ffi_llvm_type(CTypeKind k) {
    switch (k) {
        case CT_VOID: return "void";
        case CT_BOOL:
        case CT_I8:
        case CT_U8: return "i8";
        case CT_I16:
        case CT_U16: return "i16";
        case CT_I32:
        case CT_U32: return "i32";
        case CT_I64:
        case CT_U64: return "i64";
        case CT_F32: return "float";
        case CT_F64: return "double";
        case CT_CSTRING:
        case CT_PTR: return "ptr";
    }
    return "void";
}

static bool ffi_is_signed_int(CTypeKind k) {
    return k == CT_I8 || k == CT_I16 || k == CT_I32 || k == CT_I64;
}

// One argument, converted to the machine value its parameter type names, as
// the "<type> <reg>" text a call instruction takes.
static char *ffi_arg(IRGen *g, FnEmitter *f, Node *arg, CType *ct) {
    Val v = emit_expr(g, f, arg);
    switch (ct->k) {
        case CT_BOOL: {
            char *c = to_cond(g, f, arg, v);
            char *r = tmp(f);
            emit(f, "%s = zext i1 %s to i8", r, c);
            return str_fmt("i8 %s", r);
        }
        case CT_CSTRING: {
            declare(g, "tandem_ffi_cstring_ptr", "ptr (i64)");
            char *r = tmp(f);
            emit(f, "%s = call ptr @tandem_ffi_cstring_ptr(i64 %s)", r, box(f, v));
            return str_fmt("ptr %s", r);
        }
        case CT_PTR: {
            declare(g, "tandem_ffi_ptr_value", "ptr (i64)");
            char *r = tmp(f);
            emit(f, "%s = call ptr @tandem_ffi_ptr_value(i64 %s)", r, box(f, v));
            return str_fmt("ptr %s", r);
        }
        case CT_F64: {
            char *d = unbox(g, f, v, T_f64, arg->line, arg->col);
            return str_fmt("double %s", d);
        }
        case CT_F32: {
            char *d = unbox(g, f, v, T_f64, arg->line, arg->col);
            char *r = tmp(f);
            emit(f, "%s = fptrunc double %s to float", r, d);
            return str_fmt("float %s", r);
        }
        case CT_VOID:
            break;
        default: {
            // A Tandem number is a double, and a C integer of a narrower width
            // is where that shows: the conversion is one instruction, and it
            // saturates, so a value the type cannot hold clamps instead of
            // being undefined behaviour at the boundary.
            char *d = unbox(g, f, v, T_f64, arg->line, arg->col);
            const char *ty = ffi_llvm_type(ct->k);
            char *r = tmp(f);
            char *name = str_fmt("llvm.%s.sat.%s.f64",
                                 ffi_is_signed_int(ct->k) ? "fptosi" : "fptoui", ty);
            declare(g, name, str_fmt("%s (double)", ty));
            emit(f, "%s = call %s @%s(double %s)", r, ty, name, d);
            return str_fmt("%s %s", ty, r);
        }
    }
    return arena_strdup("i8 0");
}

// The machine result converted back into a Tandem value.
static Val ffi_result(IRGen *g, FnEmitter *f, CType *ct, const char *reg) {
    Val out;
    switch (ct->k) {
        case CT_VOID:
            out.reg = u64s(V_UNDEF);
            out.rep = REP_I64;
            return out;
        case CT_BOOL: {
            char *b = tmp(f);
            emit(f, "%s = icmp ne i8 %s, 0", b, reg);
            char *sel = tmp(f);
            emit(f, "%s = select i1 %s, i64 %s, i64 %s", sel, b, u64s(V_TRUE),
                 u64s(V_FALSE));
            out.reg = sel;
            out.rep = REP_I64;
            return out;
        }
        case CT_CSTRING: {
            declare(g, "tandem_ffi_cstring_view", "i64 (ptr)");
            char *r = tmp(f);
            emit(f, "%s = call i64 @tandem_ffi_cstring_view(ptr %s)", r, reg);
            out.reg = r;
            out.rep = REP_I64;
            return out;
        }
        case CT_PTR: {
            declare(g, "tandem_ffi_ptr_view", "i64 (ptr)");
            char *r = tmp(f);
            emit(f, "%s = call i64 @tandem_ffi_ptr_view(ptr %s)", r, reg);
            out.reg = r;
            out.rep = REP_I64;
            return out;
        }
        case CT_F64:
            out.reg = (char *)reg;
            out.rep = REP_DOUBLE;
            return out;
        case CT_F32: {
            char *r = tmp(f);
            emit(f, "%s = fpext float %s to double", r, reg);
            out.reg = r;
            out.rep = REP_DOUBLE;
            return out;
        }
        default: {
            char *r = tmp(f);
            emit(f, "%s = %s %s %s to double", r,
                 ffi_is_signed_int(ct->k) ? "sitofp" : "uitofp", ffi_llvm_type(ct->k),
                 reg);
            out.reg = r;
            out.rep = REP_DOUBLE;
            return out;
        }
    }
}

// Defines a module-level global once, however many call sites need it.
static void add_global_once(IRGen *g, const char *name, const char *type,
                            const char *linkage, const char *body) {
    for (int i = 0; i < g->ngdefs; i++)
        if (strcmp(g->gdefs[i].name, name) == 0) return;
    add_global(g, name, type, linkage, body);
}

static Val emit_ffi_call(IRGen *g, FnEmitter *f, FnNode *fn, NodeVec *args,
                         int line, int col) {
    Buf sig;
    buf_init(&sig);
    buf_str(&sig, ffi_llvm_type(fn->cRet->k));
    buf_str(&sig, " (");
    for (int i = 0; i < fn->cParams.len; i++) {
        if (i) buf_str(&sig, ", ");
        buf_str(&sig, ffi_llvm_type(fn->cParams.data[i]->k));
    }
    buf_char(&sig, ')');
    declare(g, fn->name, sig.data);
    free(sig.data);

    Buf argv;
    buf_init(&argv);
    for (int i = 0; i < args->len; i++) {
        if (i) buf_str(&argv, ", ");
        buf_str(&argv, ffi_arg(g, f, args->data[i], fn->cParams.data[i]));
    }
    // A call with no arguments carries an empty list, not an unset buffer.
    const char *argstr = argv.data ? argv.data : "";

    char *reg = NULL;
    if (fn->cRet->k == CT_VOID) {
        emit_call_here(f, line, col);
        emit(f, "call void @%s(%s)", fn->name, argstr);
    } else {
        // A lazily loaded symbol is read through a slot the first call fills:
        // a program that never calls it never needs the library, and a missing
        // one is named rather than an unresolved symbol at link time.
        char *callee = str_fmt("@%s", fn->name);
        if (fn->externLazy) {
            char *slot = str_fmt("@ffi_fn_%s", fn->name);
            add_global_once(g, slot, "ptr", "global", "null");
            char *first = tmp(f);
            emit(f, "%s = load ptr, ptr %s, align 8", first, slot);
            char *missing = tmp(f);
            emit(f, "%s = icmp eq ptr %s, null", missing, first);
            char *bindl = label(f, "ffibind");
            char *calll = label(f, "fficall");
            cond_br(f, missing, bindl, calll);
            label_line(f, bindl);
            declare(g, "tandem_ffi_bind", "void (ptr, ptr, ptr, i32, i32)");
            emit_call_here(f, line, col);
            emit(f, "call void @tandem_ffi_bind(ptr @%s, ptr @%s, ptr %s, i32 %d, i32 %d)",
                 msg_const(g, fn->externLib), msg_const(g, fn->name), slot, line, col);
            br(f, calll);
            label_line(f, calll);
            callee = tmp(f);
            emit(f, "%s = load ptr, ptr %s, align 8", callee, slot);
            char *r = tmp(f);
            emit_call_here(f, line, col);
            emit(f, "%s = call %s %s(%s)", r, ffi_llvm_type(fn->cRet->k), callee,
                 argstr);
            reg = r;
        } else {
            reg = tmp(f);
            emit_call_here(f, line, col);
            emit(f, "%s = call %s @%s(%s)", reg, ffi_llvm_type(fn->cRet->k), fn->name,
                 argstr);
        }
    }
    free(argv.data);
    return ffi_result(g, f, fn->cRet, reg);
}

static const char *cabi_llvm_type(CAbiKind k);
static bool cabi_is_unsigned(CAbiKind k);
static int cabi_kind_width(CAbiKind k);

// A call from a Tandem program into a C-ABI module (docs/c-abi-modules.md):
// open and check the module on first use, resolve the symbol once, convert the
// arguments to C values, call through the pointer, and turn the module's
// last-error into an ordinary Tandem throw. Returned strings and slices are
// copied into Tandem values and the module's buffer is released at once.
static Val emit_cabi_call(IRGen *g, FnEmitter *f, FnNode *fn, NodeVec *args, int line,
                          int col) {
    ExternModule *em = fn->cabi;
    g->cabiRefs = true;
    char *modslot = str_fmt("@cabi_mod_%d", em->id);
    add_global_once(g, modslot, "ptr", "global", "null");
    char *names_arr = str_fmt("@cabi_names_%d", em->id);
    char *sigs_arr = str_fmt("@cabi_sigs_%d", em->id);
    {
        Buf nb, sb;
        buf_init(&nb);
        buf_init(&sb);
        buf_str(&nb, "[");
        buf_str(&sb, "[");
        for (int j = 0; j < em->nfns; j++) {
            if (j) {
                buf_str(&nb, ", ");
                buf_str(&sb, ", ");
            }
            buf_printf(&nb, "ptr @%s", msg_const(g, em->fns[j]->name));
            buf_printf(&sb, "ptr @%s", msg_const(g, cabi_fn_sig(em->fns[j])));
        }
        buf_str(&nb, "]");
        buf_str(&sb, "]");
        add_global_once(g, names_arr, str_fmt("[%d x ptr]", em->nfns), "constant", nb.data);
        add_global_once(g, sigs_arr, str_fmt("[%d x ptr]", em->nfns), "constant", sb.data);
        free(nb.data);
        free(sb.data);
    }
    int fnidx = -1;
    for (int j = 0; j < em->nfns; j++)
        if (em->fns[j] == fn) fnidx = j;
    char *fnslot = str_fmt("@cabi_fn_%d_%d", em->id, fnidx);
    add_global_once(g, fnslot, "ptr", "global", "null");

    // Evaluate the arguments and convert them to C values before binding the
    // module: argument evaluation is ordinary Tandem code.
    char *cargs[32];
    int np = fn->params.len;
    if (np > 32) np = 32;
    int has_spread = 0;
    for (int i = 0; i < args->len; i++)
        if (args->data[i]->kind == N_SPREAD) has_spread = 1;
    if (has_spread) {
        // The checker refuses a spread over a declared C-ABI function; a
        // fallback keeps the IR well-formed if it ever gets here.
        emit(f, "unreachable");
        f->terminated = true;
        return (Val){u64s(V_UNDEF), REP_I64};
    }
    for (int i = 0; i < np; i++) {
        Val v = emit_expr(g, f, args->data[i]);
        char *val = box(f, v);
        CAbiKind elem = CABIK_VOID;
        CAbiKind k = (CAbiKind)cabi_kind_ann(fn->params.data[i]->ann, &elem);
        switch (k) {
            case CABIK_I8: case CABIK_U8: case CABIK_I16: case CABIK_U16:
            case CABIK_I32: case CABIK_U32: case CABIK_I64: case CABIK_U64: {
                const char *helper = cabi_is_unsigned(k) ? "tandem_cabi_u64_from_value"
                                                          : "tandem_cabi_i64_from_value";
                declare(g, helper, "i64 (i64)");
                char *r = tmp(f);
                emit(f, "%s = call i64 @%s(i64 %s)", r, helper, val);
                const char *ty = cabi_llvm_type(k);
                if (cabi_kind_width(k) < 64) {
                    char *t = tmp(f);
                    emit(f, "%s = trunc i64 %s to %s", t, r, ty);
                    r = t;
                }
                cargs[i] = r;
                break;
            }
            case CABIK_F64: {
                declare(g, "tandem_cabi_f64_from_value", "double (i64)");
                char *r = tmp(f);
                emit(f, "%s = call double @tandem_cabi_f64_from_value(i64 %s)", r, val);
                cargs[i] = r;
                break;
            }
            case CABIK_BOOL: {
                declare(g, "tandem_cabi_bool_from_value", "i32 (i64)");
                char *r = tmp(f);
                emit(f, "%s = call i32 @tandem_cabi_bool_from_value(i64 %s)", r, val);
                char *t = tmp(f);
                emit(f, "%s = trunc i32 %s to i1", t, r);
                cargs[i] = t;
                break;
            }
            case CABIK_CHAR: {
                declare(g, "tandem_cabi_char_from_value", "i32 (i64)");
                char *r = tmp(f);
                emit(f, "%s = call i32 @tandem_cabi_char_from_value(i64 %s)", r, val);
                cargs[i] = r;
                break;
            }
            case CABIK_STRING: {
                declare(g, "tandem_cabi_str_from_value", "void (i64, ptr, ptr)");
                char *pp = alloca_(f, "ptr", str_fmt("cabi_p%d", f->n++));
                char *ll = alloca_(f, "i64", str_fmt("cabi_l%d", f->n++));
                emit(f, "call void @tandem_cabi_str_from_value(i64 %s, ptr %s, ptr %s)", val,
                     pp, ll);
                char *pv = tmp(f);
                emit(f, "%s = load ptr, ptr %s, align 8", pv, pp);
                char *lv = tmp(f);
                emit(f, "%s = load i64, ptr %s, align 8", lv, ll);
                char *a = tmp(f);
                emit(f, "%s = insertvalue %%tdm_str { ptr null, i64 0 }, ptr %s, 0", a, pv);
                char *r = tmp(f);
                emit(f, "%s = insertvalue %%tdm_str %s, i64 %s, 1", r, a, lv);
                cargs[i] = r;
                break;
            }
            case CABIK_CSTRING: {
                declare(g, "tandem_cabi_cstring_from_value", "ptr (i64)");
                char *r = tmp(f);
                emit(f, "%s = call ptr @tandem_cabi_cstring_from_value(i64 %s)", r, val);
                cargs[i] = r;
                break;
            }
            case CABIK_PTR: {
                declare(g, "tandem_cabi_ptr_from_value", "ptr (i64)");
                char *r = tmp(f);
                emit(f, "%s = call ptr @tandem_cabi_ptr_from_value(i64 %s)", r, val);
                cargs[i] = r;
                break;
            }
            case CABIK_SLICE: {
                declare(g, "tandem_cabi_array_to_slice", "void (i64, i32, ptr, ptr)");
                char *pp = alloca_(f, "ptr", str_fmt("cabi_p%d", f->n++));
                char *ll = alloca_(f, "i64", str_fmt("cabi_l%d", f->n++));
                emit(f, "call void @tandem_cabi_array_to_slice(i64 %s, i32 %d, ptr %s, ptr %s)",
                     val, (int)elem, pp, ll);
                char *pv = tmp(f);
                emit(f, "%s = load ptr, ptr %s, align 8", pv, pp);
                char *lv = tmp(f);
                emit(f, "%s = load i64, ptr %s, align 8", lv, ll);
                char *a = tmp(f);
                emit(f, "%s = insertvalue %%tdm_slice { ptr null, i64 0 }, ptr %s, 0", a, pv);
                char *r = tmp(f);
                emit(f, "%s = insertvalue %%tdm_slice %s, i64 %s, 1", r, a, lv);
                cargs[i] = r;
                break;
            }
            default:
                cargs[i] = u64s(V_UNDEF);
                break;
        }
    }

    // Open and verify the module once; the declaration's whole list is checked
    // against its manifest before any of its code runs.
    declare(g, "tandem_cabi_open", "ptr (ptr, i32, ptr, ptr)");
    char *h0 = tmp(f);
    emit(f, "%s = load ptr, ptr %s, align 8", h0, modslot);
    char *isnull = tmp(f);
    emit(f, "%s = icmp eq ptr %s, null", isnull, h0);
    char *lopen = label(f, "cabiopen"), *lhave = label(f, "cabihave");
    cond_br(f, isnull, lopen, lhave);
    label_line(f, lopen);
    char *h1 = tmp(f);
    emit(f, "%s = call ptr @tandem_cabi_open(ptr @%s, i32 %d, ptr %s, ptr %s)", h1,
         msg_const(g, em->path), em->nfns, names_arr, sigs_arr);
    emit(f, "store ptr %s, ptr %s, align 8", h1, modslot);
    br(f, lhave);
    label_line(f, lhave);
    char *h = tmp(f);
    emit(f, "%s = load ptr, ptr %s, align 8", h, modslot);
    emit_call_here(f, line, col);
    emit_exception_check(g, f);

    // Resolve the function pointer once per declared function.
    declare(g, "tandem_cabi_sym", "ptr (ptr, ptr)");
    char *fp0 = tmp(f);
    emit(f, "%s = load ptr, ptr %s, align 8", fp0, fnslot);
    char *fnull = tmp(f);
    emit(f, "%s = icmp eq ptr %s, null", fnull, fp0);
    char *lsym = label(f, "cabisym"), *lcall = label(f, "cabicall");
    cond_br(f, fnull, lsym, lcall);
    label_line(f, lsym);
    char *fp1 = tmp(f);
    emit(f, "%s = call ptr @tandem_cabi_sym(ptr %s, ptr @%s)", fp1, h,
         msg_const(g, fn->name));
    emit(f, "store ptr %s, ptr %s, align 8", fp1, fnslot);
    emit_call_here(f, line, col);
    emit_exception_check(g, f);
    br(f, lcall);
    label_line(f, lcall);
    char *fp = tmp(f);
    emit(f, "%s = load ptr, ptr %s, align 8", fp, fnslot);

    Buf argstr;
    buf_init(&argstr);
    for (int i = 0; i < np; i++) {
        if (i) buf_str(&argstr, ", ");
        buf_printf(&argstr, "%s %s", cabi_llvm_type((CAbiKind)cabi_kind_ann(
                                               fn->params.data[i]->ann, NULL)),
                   cargs[i]);
    }
    CAbiKind relem = CABIK_VOID;
    CAbiKind rk = (CAbiKind)cabi_kind_ann(fn->ret, &relem);
    const char *retty = cabi_llvm_type(rk);
    char *res = NULL;
    if (rk == CABIK_VOID) {
        emit_call_here(f, line, col);
        emit(f, "call void %s(%s)", fp, argstr.data ? argstr.data : "");
    } else {
        res = tmp(f);
        emit_call_here(f, line, col);
        emit(f, "%s = call %s %s(%s)", res, retty, fp, argstr.data ? argstr.data : "");
    }
    free(argstr.data);
    declare(g, "tandem_cabi_raise_if_error", "void (ptr)");
    emit(f, "call void @tandem_cabi_raise_if_error(ptr %s)", h);
    emit_exception_check(g, f);

    if (rk == CABIK_VOID) return (Val){u64s(V_UNDEF), REP_I64};
    char *out = NULL;
    switch (rk) {
        case CABIK_I8: case CABIK_U8: case CABIK_I16: case CABIK_U16:
        case CABIK_I32: case CABIK_U32: case CABIK_I64: case CABIK_U64: {
            const char *helper = cabi_is_unsigned(rk) ? "tandem_cabi_value_from_u64"
                                                       : "tandem_cabi_value_from_i64";
            declare(g, helper, "i64 (i64)");
            char *x = res;
            if (cabi_kind_width(rk) < 64) {
                char *e = tmp(f);
                emit(f, "%s = %s %s %s to i64", e, cabi_is_unsigned(rk) ? "zext" : "sext",
                     retty, res);
                x = e;
            }
            out = tmp(f);
            emit(f, "%s = call i64 @%s(i64 %s)", out, helper, x);
            break;
        }
        case CABIK_F64: {
            declare(g, "tandem_cabi_value_from_f64", "i64 (double)");
            out = tmp(f);
            emit(f, "%s = call i64 @tandem_cabi_value_from_f64(double %s)", out, res);
            break;
        }
        case CABIK_BOOL: {
            declare(g, "tandem_cabi_value_from_bool", "i64 (i32)");
            char *z = tmp(f);
            emit(f, "%s = zext i1 %s to i32", z, res);
            out = tmp(f);
            emit(f, "%s = call i64 @tandem_cabi_value_from_bool(i32 %s)", out, z);
            break;
        }
        case CABIK_CHAR: {
            declare(g, "tandem_cabi_value_from_char", "i64 (i32)");
            out = tmp(f);
            emit(f, "%s = call i64 @tandem_cabi_value_from_char(i32 %s)", out, res);
            break;
        }
        case CABIK_STRING: {
            declare(g, "tandem_cabi_str_from_c", "i64 (ptr, i64)");
            declare(g, "tandem_cabi_free_str", "void (ptr, ptr, i64)");
            char *p = tmp(f);
            emit(f, "%s = extractvalue %%tdm_str %s, 0", p, res);
            char *l = tmp(f);
            emit(f, "%s = extractvalue %%tdm_str %s, 1", l, res);
            out = tmp(f);
            emit(f, "%s = call i64 @tandem_cabi_str_from_c(ptr %s, i64 %s)", out, p, l);
            emit(f, "call void @tandem_cabi_free_str(ptr %s, ptr %s, i64 %s)", h, p, l);
            break;
        }
        case CABIK_SLICE: {
            declare(g, "tandem_cabi_slice_to_array", "i64 (ptr, i64, i32)");
            declare(g, "tandem_cabi_free_array", "void (ptr, ptr, i64)");
            char *p = tmp(f);
            emit(f, "%s = extractvalue %%tdm_slice %s, 0", p, res);
            char *l = tmp(f);
            emit(f, "%s = extractvalue %%tdm_slice %s, 1", l, res);
            out = tmp(f);
            emit(f, "%s = call i64 @tandem_cabi_slice_to_array(ptr %s, i64 %s, i32 %d)", out,
                 p, l, (int)relem);
            emit(f, "call void @tandem_cabi_free_array(ptr %s, ptr %s, i64 %s)", h, p, l);
            break;
        }
        case CABIK_CSTRING: {
            declare(g, "tandem_cabi_value_from_cstring", "i64 (ptr)");
            out = tmp(f);
            emit(f, "%s = call i64 @tandem_cabi_value_from_cstring(ptr %s)", out, res);
            break;
        }
        case CABIK_PTR: {
            declare(g, "tandem_cabi_value_from_ptr", "i64 (ptr)");
            out = tmp(f);
            emit(f, "%s = call i64 @tandem_cabi_value_from_ptr(ptr %s)", out, res);
            break;
        }
        default:
            out = u64s(V_UNDEF);
            break;
    }
    return (Val){out ? out : u64s(V_UNDEF), REP_I64};
}

static char *emit_direct_call(IRGen *g, FnEmitter *f, FnNode *fn, const char *self,
                              NodeVec *args, bool method_self) {
    if (fn->info->isMem) {
        Argv argv = emit_argv(g, f, args);
        char *v = tmp(f);
        emit(f, "%s = call i64 @t_fn_%d(i64 %s, i32 %s, ptr %s)", v, fn->info->id, self,
             argv.argc, argv.ptr);
        return v;
    }
    int argc = args->len > 6 ? 6 : args->len;
    char *vals[6];
    for (int i = 0; i < argc; i++) {
        Val v = emit_expr(g, f, args->data[i]);
        vals[i] = box(f, v);
    }
    return emit_call_values(g, f, fn, self, vals, argc, method_self);
}

// `s.charCodeAt(i)`, when the receiver really is an ASCII string and the index
// really is a number inside it, is a pointer test, a tag test, a bounds test and
// a byte load: no call, no dispatch through the method switch, and no number
// formatter for the index. Everything else takes the same call this replaces --
// a receiver that is not a string, a string that is not ASCII (where a
// code-point index is not a byte offset), a negative, fractional, infinite or
// non-numeric index. That call is the enforcer of the rule: whatever this path
// answers, the call answers the same, because the guard only admits the case
// where the two cannot differ.
//
// The pointer test comes before any header is read. A string-typed expression
// can hold a tagged immediate -- a subscript past the end answers undefined --
// and `inttoptr` of one of those and a header load is the crash this guard is
// here to reject.
static Val emit_str_charcode(IRGen *g, FnEmitter *f, Node *e, char *recv,
                             Node *arg) {
    const unsigned long long kPtrTag = 0x7FFAULL;
    const int kStrTag = 1;  // T_STR

    Val av = emit_expr(g, f, arg);
    char *argbox = box(f, av);

    char *slow = label(f, "ccacall");
    char *done = label(f, "ccadone");

    Node *recv_node = e->as.call.callee->kind == N_MEMBER
                          ? e->as.call.callee->as.member.object
                          : NULL;
    Sym *recv_sym = recv_node && recv_node->kind == N_NAME
                        ? recv_node->as.name.sym
                        : NULL;
    int hat = -1;
    bool hoisted = recv_sym && recv_node->t && recv_node->t->k == TY_STRING &&
                   str_head_lookup(f, recv_sym, &hat);
    char *p, *isascii, *len_d;
    if (hoisted) {
        p = f->strheads[hat].ptr;
        isascii = f->strheads[hat].ascii;
        len_d = f->strheads[hat].len_d;
    } else {
        char *hi = tmp(f);
        emit(f, "%s = lshr i64 %s, 48", hi, recv);
        char *isptr = tmp(f);
        emit(f, "%s = icmp eq i64 %s, %llu", isptr, hi, kPtrTag);
        char *tagged = label(f, "ccatag");
        cond_br(f, isptr, tagged, slow);

        label_line(f, tagged);
        p = as_ptr(f, recv);
        char *tag = tmp(f);
        emit(f, "%s = load i32, ptr %s, align 4", tag, p);
        char *isstr = tmp(f);
        emit(f, "%s = icmp eq i32 %s, %d", isstr, tag, kStrTag);
        char *str = label(f, "ccastr");
        cond_br(f, isstr, str, slow);

        label_line(f, str);
        char *cap_slot = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", cap_slot, p, OFF_STR_CAP);
        char *cap = tmp(f);
        emit(f, "%s = load i32, ptr %s, align 4", cap, cap_slot);
        char *ascii_bits = tmp(f);
        emit(f, "%s = and i32 %s, %u", ascii_bits, cap, (unsigned)STR_ASCII);
        isascii = tmp(f);
        emit(f, "%s = icmp ne i32 %s, 0", isascii, ascii_bits);
        char *len_slot = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", len_slot, p, OFF_STR_LEN);
        char *len = tmp(f);
        emit(f, "%s = load i32, ptr %s, align 4", len, len_slot);
        len_d = tmp(f);
        emit(f, "%s = uitofp i32 %s to double", len_d, len);
    }

    // The index doubles as the guard's subject, so a boxed one has to be proved
    // to be a number before it is read as one.
    char *idx = av.reg;
    char *numeric = NULL;
    if (av.rep != REP_DOUBLE) {
        char *a_hi = tmp(f);
        emit(f, "%s = lshr i64 %s, 48", a_hi, argbox);
        char *biased = tmp(f);
        emit(f, "%s = add i64 %s, %s", biased, a_hi, u64s(TAG_BIAS));
        char *isnum = tmp(f);
        emit(f, "%s = icmp ugt i64 %s, 3", isnum, biased);
        numeric = isnum;
        idx = tmp(f);
        emit(f, "%s = bitcast i64 %s to double", idx, argbox);
    }
    // ToIntegerOrInfinity truncates toward zero, so the whole domain this path
    // may take is `-1 < i < len`: below zero truncates out of range, at or above
    // the length is out of range, and a NaN compares false to both tests and
    // leaves for the call.
    //
    // The two tests are branches rather than a chain of `and`s on purpose. An
    // `and` chain makes the guard a value, and a value the codegen is free to
    // compute with packed compares and a single branch -- which is what it did
    // once a third arm hung off the same guard, at four instructions a character
    // on `string-parts`' 800,000-character ASCII loop. As branches, the ASCII
    // arm reaches its byte load through the two compares it always had, and the
    // wide arm hangs off the point where the index is already known to be in the
    // string.
    char *above = tmp(f);
    emit(f, "%s = fcmp ogt double %s, %s", above, idx, double_lit(-1.0));
    char *after_above = label(f, "ccalo");
    cond_br(f, above, after_above, slow);
    label_line(f, after_above);
    char *below = tmp(f);
    emit(f, "%s = fcmp olt double %s, %s", below, idx, len_d);
    char *in_range = label(f, "ccainrange");
    if (numeric) {
        char *num_test = label(f, "ccanum");
        cond_br(f, below, num_test, slow);
        label_line(f, num_test);
        char *num_ok = label(f, "ccanumok");
        cond_br(f, numeric, num_ok, slow);
        label_line(f, num_ok);
    } else {
        cond_br(f, below, in_range, slow);
        label_line(f, in_range);
    }
    char *fast = label(f, "ccafast");
    // A string that is not ASCII is a code-point read: `tandem_str_cp_at`
    // answers it, and it is a call to one small function rather than to the
    // runtime's method switch. Every index that reaches this point is inside the
    // string and, when the index was boxed, a number; every other index left for
    // the method call at one of the branches above, and the call stays the
    // enforcer of the rule.
    // An index the emitter already holds as a double needs no number test: it
    // is a number by construction, so the same arm serves it with the range
    // tests alone.
    bool idx_is_number = numeric != NULL || av.rep == REP_DOUBLE;
    char *widerecv = label(f, "ccawide");
    char *widedo = NULL;
    char *outwide = NULL;
    cond_br(f, isascii, fast, idx_is_number ? widerecv : slow);
    if (idx_is_number) {
        label_line(f, widerecv);
        widedo = widerecv;
        declare(g, "tandem_str_cp_at", "double (i64, double)");
        emit_call_here(f, e->line, e->col);
        // ToIntegerOrInfinity before the read: a fraction truncates toward
        // zero, so `charCodeAt(-0.5)` is the first character and not an index
        // below it. The method arm this replaces truncates the same way; a
        // direct call that passed the fraction through would answer NaN where
        // the call answers a character.
        char *wide_i = tmp(f);
        emit(f, "%s = fptosi double %s to i64", wide_i, idx);
        char *wide_d = tmp(f);
        emit(f, "%s = sitofp i64 %s to double", wide_d, wide_i);
        char *wcp = tmp(f);
        emit(f, "%s = call double @tandem_str_cp_at(i64 %s, double %s)", wcp, recv,
             wide_d);
        outwide = tmp(f);
        emit(f, "%s = bitcast double %s to i64", outwide, wcp);
        br(f, done);
    }

    label_line(f, fast);
    char *i = tmp(f);
    emit(f, "%s = fptosi double %s to i64", i, idx);
    char *data = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", data, p, STR_HEADER_BYTES);
    char *at = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %s", at, data, i);
    char *byte = tmp(f);
    emit(f, "%s = load i8, ptr %s, align 1", byte, at);
    char *wide = tmp(f);
    emit(f, "%s = zext i8 %s to i32", wide, byte);
    char *code = tmp(f);
    emit(f, "%s = uitofp i32 %s to double", code, wide);
    char *outfast = tmp(f);
    emit(f, "%s = bitcast double %s to i64", outfast, code);
    br(f, done);

    label_line(f, slow);
    declare(g, "tandem_str_method",
            "i64 (i32, i64, i32, i64, i64, i64, i64, i64, i64)");
    emit_call_here(f, e->line, e->col);
    char *outslow = tmp(f);
    emit(f, "%s = call i64 @tandem_str_method(i32 %d, i64 %s, i32 1, i64 %s, "
            "i64 %s, i64 %s, i64 %s, i64 %s, i64 %s)",
         outslow, CG_M_STR_CHARCODE, recv, argbox, u64s(V_UNDEF), u64s(V_UNDEF),
         u64s(V_UNDEF), u64s(V_UNDEF), u64s(V_UNDEF));
    br(f, done);

    label_line(f, done);
    char *out = tmp(f);
    if (widedo) {
        emit(f, "%s = phi i64 [ %s, %%%s ], [ %s, %%%s ], [ %s, %%%s ]", out,
             outfast, fast, outwide, widedo, outslow, slow);
    } else {
        emit(f, "%s = phi i64 [ %s, %%%s ], [ %s, %%%s ]", out, outfast, fast,
             outslow, slow);
    }
    Val v = {out, REP_I64};
    return v;
}

// The fused key paths for Map and Set calls whose receiver is not statically a
// class: `m.has("k" + n)` builds and hashes the key bytes without a temporary
// Str, `m.set("k" + n, v)` hashes the digits as they are written, and numeric
// `has`/`add` skip the tag tests inside the runtime hash. A receiver that is
// not the exact native class takes the ordinary method call inside the helper,
// so subclasses and same-named user methods keep their semantics.
static bool emit_fast_collection_call(IRGen *g, FnEmitter *f, Node *e, Val recv_val,
                                   Val *result) {
    if (!e->as.call.callee || e->as.call.callee->kind != N_MEMBER) return false;
    Node *member = e->as.call.callee;
    if (member->as.member.optional || e->as.call.optional) return false;
    const char *prop = member->as.member.prop;
    if (!prop) return false;
    bool is_has = strcmp(prop, "has") == 0;
    bool is_set = strcmp(prop, "set") == 0;
    bool is_add = strcmp(prop, "add") == 0;
    NodeVec *args = &e->as.call.args;
    if (is_has && args->len != 1) return false;
    if (is_set && args->len != 2) return false;
    if (is_add && args->len != 1) return false;
    if (!is_has && !is_set && !is_add) return false;
    Node *arg = args->data[0];
    Node *l = NULL;
    Node *r = NULL;
    bool text_num = false;
    if (arg->kind == N_BINARY && arg->as.binary.op == OP_ADD) {
        l = arg->as.binary.left;
        r = arg->as.binary.right;
        if (l->t && r->t && l->t->k == TY_STRING && r->t->k == TY_NUMBER)
            text_num = true;
    }
    char *recv = box(f, recv_val);
    if (text_num && is_has) {
        Val tv = emit_expr(g, f, l);
        char *tbox = box(f, tv);
        Val nv = emit_expr(g, f, r);
        char *nbox = box(f, nv);
        declare(g, "tandem_map_has_text_num", "i64 (i64, i64, i64, i32, i32)");
        char *v = tmp(f);
        emit_call_here(f, e->line, e->col);
        emit(f, "%s = call i64 @tandem_map_has_text_num(i64 %s, i64 %s, i64 %s, "
                "i32 %d, i32 %d)",
             v, recv, tbox, nbox, e->line, e->col);
        *result = (Val){v, REP_I64};
        return true;
    }
    if (text_num && is_set) {
        Val tv = emit_expr(g, f, l);
        char *tbox = box(f, tv);
        Val nv = emit_expr(g, f, r);
        char *nbox = box(f, nv);
        Val vv = emit_expr(g, f, args->data[1]);
        char *vbox = box(f, vv);
        declare(g, "tandem_map_set_text_num", "i64 (i64, i64, i64, i64, i32, i32)");
        char *v = tmp(f);
        emit_call_here(f, e->line, e->col);
        emit(f, "%s = call i64 @tandem_map_set_text_num(i64 %s, i64 %s, i64 %s, "
                "i64 %s, i32 %d, i32 %d)",
             v, recv, tbox, nbox, vbox, e->line, e->col);
        *result = (Val){v, REP_I64};
        return true;
    }
    if (is_has && arg->t && arg->t->k == TY_NUMBER) {
        Val kv = emit_expr(g, f, arg);
        char *kbox = box(f, kv);
        declare(g, "tandem_map_has_num", "i64 (i64, i64, i32, i32)");
        char *v = tmp(f);
        emit_call_here(f, e->line, e->col);
        emit(f, "%s = call i64 @tandem_map_has_num(i64 %s, i64 %s, i32 %d, i32 %d)", v,
             recv, kbox, e->line, e->col);
        *result = (Val){v, REP_I64};
        return true;
    }
    if (is_add && arg->t && arg->t->k == TY_NUMBER) {
        Val kv = emit_expr(g, f, arg);
        char *kbox = box(f, kv);
        declare(g, "tandem_set_add_num", "i64 (i64, i64, i32, i32)");
        char *v = tmp(f);
        emit_call_here(f, e->line, e->col);
        emit(f, "%s = call i64 @tandem_set_add_num(i64 %s, i64 %s, i32 %d, i32 %d)", v,
             recv, kbox, e->line, e->col);
        *result = (Val){v, REP_I64};
        return true;
    }
    return false;
}

static Val emit_call(IRGen *g, FnEmitter *f, Node *e) {
    NodeVec *args = &e->as.call.args;
    // The body of a reserved builder loop: the literal's bytes go straight at
    // the cursor and the cursor advances. See try_builder_loop.
    if (f->builder_slot && e->as.call.callee &&
        e->as.call.callee->kind == N_MEMBER && e->as.call.callee->as.member.prop &&
        strcmp(e->as.call.callee->as.member.prop, "append") == 0 &&
        e->as.call.callee->as.member.object &&
        e->as.call.callee->as.member.object->kind == N_NAME &&
        e->as.call.callee->as.member.object->as.name.sym == f->builder_sym) {
        char *cur = tmp(f);
        emit(f, "%s = load i64, ptr %s, align 8", cur, f->builder_slot);
        char *dst = tmp(f);
        emit(f, "%s = inttoptr i64 %s to ptr", dst, cur);
        int n = f->builder_lit_len;
        if (n == 1)
            emit(f, "store i8 %d, ptr %s, align 1",
                 (int)(f->builder_lit_bits & 0xffu), dst);
        else if (n == 2)
            emit(f, "store i16 %d, ptr %s, align 1",
                 (int)(f->builder_lit_bits & 0xffffu), dst);
        else if (n == 4)
            emit(f, "store i32 %u, ptr %s, align 1",
                 (unsigned)(f->builder_lit_bits & 0xffffffffu), dst);
        else
            emit(f, "store i64 %llu, ptr %s, align 1",
                 (unsigned long long)f->builder_lit_bits, dst);
        char *next = tmp(f);
        emit(f, "%s = add i64 %s, %d", next, cur, n);
        emit(f, "store i64 %s, ptr %s, align 8", next, f->builder_slot);
        Val out = {u64s(V_UNDEF), REP_I64};
        return out;
    }
    bool has_spread = false;
    for (int i = 0; i < args->len; i++) {
        if (args->data[i]->kind == N_SPREAD) has_spread = true;
    }

    if (e->as.call.methodId) {
        Node *callee = e->as.call.callee;
        Val recv_val = emit_expr(g, f, callee->as.member.object);
        char *recv = box(f, recv_val);
        // `a?.m()` guards on the receiver, `a.m?.()` on the callee.
        if (e->as.call.optional || callee->as.member.optional)
            emit_chain_check(f, recv);
        const MethodInfo *info = method_by_id(e->as.call.methodId);
        MethodFamily family = info ? info->family : FAM_HOST;

        // `xs.map(x => ...)` with the arrow written at the call site and
        // capturing nothing: see emit_array_map_arrow.
        if (family == FAM_ARR && !has_spread && args->len == 1 &&
            e->as.call.methodId == 28 /* M_ARR_MAP */ &&
            args->data[0]->kind == N_FN && args->data[0]->as.fnExpr.fn) {
            FnNode *cb = args->data[0]->as.fnExpr.fn;
            if (!cb->isAsync && !cb->isGenerator && cb->captures.len == 0 &&
                cb->info && !cb->info->isMem && cb->params.len <= 1)
                return emit_array_map_arrow(g, f, e, recv, cb);
        }

        // `xs.filter(x => ...)` with a call-site arrow: see emit_array_filter_arrow.
        if (family == FAM_ARR && !has_spread && args->len == 1 &&
            e->as.call.methodId == 29 /* M_ARR_FILTER */ &&
            args->data[0]->kind == N_FN && args->data[0]->as.fnExpr.fn) {
            FnNode *cb = args->data[0]->as.fnExpr.fn;
            if (!cb->isAsync && !cb->isGenerator && cb->captures.len == 0 &&
                cb->info && !cb->info->isMem && cb->params.len <= 1)
                return emit_array_filter_arrow(g, f, e, recv, cb);
        }

        // `Math.sqrt(n)` on a number the checker has already proved is a
        // number: the intrinsic, not a call into the runtime. The call costs
        // more than the arithmetic around it in a floating-point loop -- in
        // nbody it was 28% of the whole benchmark. A `Math.sqrt(any)` keeps
        // the call, because the runtime is what rejects a non-number.
        if (e->as.call.methodId == CG_M_MATH_SQRT && !has_spread && args->len == 1 &&
            args->data[0]->t && args->data[0]->t->k == TY_NUMBER) {
            Val arg = emit_expr(g, f, args->data[0]);
            char *x = unbox(g, f, arg, args->data[0]->t, e->line, e->col);
            declare(g, "llvm.sqrt.f64", "double (double)");
            char *v = tmp(f);
            emit_call_here(f, e->line, e->col);
            emit(f, "%s = call double @llvm.sqrt.f64(double %s)", v, x);
            Val out = {v, REP_DOUBLE};
            return out;
        }

        // `arr.push(v)` on an array the compiler knows is an array: store
        // straight into the spare capacity and only call out to grow. This is
        // the inner loop of any program that fills an array.
        if (e->as.call.methodId == CG_M_ARR_PUSH && !has_spread && args->len == 1 &&
            callee->as.member.object->t &&
            callee->as.member.object->t->k == TY_ARRAY) {
            Val pushed = emit_expr(g, f, args->data[0]);
            char *value = box(f, pushed);
            char *arr = as_ptr(f, recv);
            // The value this store will write is not provably a number unless
            // the array's own element type says so, and a payload flagged as
            // numbers must not receive a pointer: clear the flag first.
            if (array_may_be_numbers(callee->as.member.object->t)) {
                declare(g, "tandem_array_forget_numbers", "void (i64)");
                emit(f, "call void @tandem_array_forget_numbers(i64 %s)", recv);
            }
            char *len_slot = tmp(f);
            emit(f, "%s = getelementptr i8, ptr %s, i64 %d", len_slot, arr,
                 OFF_ARR_LEN);
            char *data_slot = tmp(f);
            emit(f, "%s = getelementptr i8, ptr %s, i64 %d", data_slot, arr,
                 OFF_ARR_DATA);
            char *len = tmp(f);
            emit(f, "%s = load i32, ptr %s, align 4", len, len_slot);
            // A counted loop reserved room for every append in its preheader
            // (try_push_loop), so nothing in this body can find the buffer
            // full: the store is the whole of `push`, with no test and no call.
            bool reserved = false;
            if (callee->as.member.object->kind == N_NAME) {
                Sym *rs = callee->as.member.object->as.name.sym;
                for (int ri = 0; ri < f->nreserved; ri++)
                    if (f->reserved_syms[ri] == rs) reserved = true;
            }
            if (reserved) {
                char *data = tmp(f);
                emit(f, "%s = load ptr, ptr %s, align 8", data, data_slot);
                char *slot = tmp(f);
                emit(f, "%s = getelementptr i64, ptr %s, i32 %s", slot, data, len);
                emit(f, "store i64 %s, ptr %s, align 8", value, slot);
                char *len1 = tmp(f);
                emit(f, "%s = add i32 %s, 1", len1, len);
                emit(f, "store i32 %s, ptr %s, align 4", len1, len_slot);
                char *asdouble = tmp(f);
                emit(f, "%s = uitofp i32 %s to double", asdouble, len1);
                Val out = {asdouble, REP_DOUBLE};
                return out;
            }
            char *cap_slot = tmp(f);
            emit(f, "%s = getelementptr i8, ptr %s, i64 %d", cap_slot, arr,
                 OFF_ARR_CAP);
            char *cap = tmp(f);
            emit(f, "%s = load i32, ptr %s, align 4", cap, cap_slot);
            char *full = tmp(f);
            emit(f, "%s = icmp uge i32 %s, %s", full, len, cap);
            char *grow = label(f, "pushgrow");
            char *store = label(f, "pushstore");
            char *done = label(f, "pushdone");
            cond_br(f, full, grow, store);

            label_line(f, grow);
            declare(g, "tandem_array_push", "void (i64, i64)");
            emit(f, "call void @tandem_array_push(i64 %s, i64 %s)", recv, value);
            br(f, done);

            label_line(f, store);
            // A value the checker cannot call a string clears the buffer's
            // all-strings flag, because this store never reaches the helper that
            // maintains it. A push of a string says nothing: an empty buffer
            // starts out all strings and stays one.
            if (!numbers_array(callee->as.member.object->t) &&
                !is_string_expr(e->as.call.args.data[0])) {
                declare(g, "tandem_array_forget_strings", "void (i64)");
                emit(f, "call void @tandem_array_forget_strings(i64 %s)", recv);
            }
            char *data = tmp(f);
            emit(f, "%s = load ptr, ptr %s, align 8", data, data_slot);
            char *slot = tmp(f);
            emit(f, "%s = getelementptr i64, ptr %s, i32 %s", slot, data, len);
            emit(f, "store i64 %s, ptr %s, align 8", value, slot);
            char *len1 = tmp(f);
            emit(f, "%s = add i32 %s, 1", len1, len);
            emit(f, "store i32 %s, ptr %s, align 4", len1, len_slot);
            br(f, done);

            // push returns the new length; reading it back covers both paths.
            label_line(f, done);
            char *result = tmp(f);
            emit(f, "%s = load i32, ptr %s, align 4", result, len_slot);
            char *asdouble = tmp(f);
            emit(f, "%s = uitofp i32 %s to double", asdouble, result);
            Val out = {asdouble, REP_DOUBLE};
            return out;
        }

        // `s.charCodeAt(i)` on an ASCII string reads a byte instead of calling
        // the method switch; the call is kept as the arm every other shape
        // takes, including this one's own fallbacks.
        if (family == FAM_STR && e->as.call.methodId == CG_M_STR_CHARCODE &&
            !has_spread && args->len == 1)
            return emit_str_charcode(g, f, e, recv, args->data[0]);

        if (family != FAM_PROMISE && !has_spread && args->len <= 6) {
            // Direct call into the method family: no argv array, no dispatch.
            char *vals[6];
            for (int i = 0; i < args->len; i++) {
                Val v = emit_expr(g, f, args->data[i]);
                vals[i] = box(f, v);
            }
            for (int i = args->len; i < 6; i++) vals[i] = u64s(V_UNDEF);
            const char *name = family == FAM_STR    ? "tandem_str_method"
                               : family == FAM_ARR  ? "tandem_arr_method"
                               : family == FAM_HOST ? "tandem_host_method"
                               : family == FAM_CORO ? "tandem_coro_method"
                               : family == FAM_NUM  ? "tandem_num_method"
                                                    : "tandem_bool_method";
            declare(g, name, "i64 (i32, i64, i32, i64, i64, i64, i64, i64, i64)");
            Buf joined;
            buf_init(&joined);
            for (int i = 0; i < 6; i++) {
                if (i) buf_str(&joined, ", ");
                buf_printf(&joined, "i64 %s", vals[i]);
            }
            char *v = tmp(f);
            emit_call_here(f, e->line, e->col);
            emit(f, "%s = call i64 @%s(i32 %d, i64 %s, i32 %d, %s)", v, name,
                 e->as.call.methodId, recv, args->len, joined.data);
            free(joined.data);
            Val out = {v, REP_I64};
            return out;
        }
        Argv argv = emit_argv(g, f, args);
        declare(g, "tandem_method_call", "i64 (i32, i64, i32, ptr, i32, i32)");
        char *v = tmp(f);
        emit_call_here(f, e->line, e->col);
        emit(f, "%s = call i64 @tandem_method_call(i32 %d, i64 %s, i32 %s, ptr %s, i32 %d, i32 %d)",
             v, e->as.call.methodId, recv, argv.argc, argv.ptr, e->line, e->col);
        Val out = {v, REP_I64};
        return out;
    }

    if (e->as.call.builtinId && !has_spread && args->len <= 6)
        return emit_builtin_call(g, f, e, e->as.call.builtinId, args);

    if (e->as.call.target && e->as.call.target->isExtern && !has_spread) {
        if (e->as.call.target->cabi)
            return emit_cabi_call(g, f, e->as.call.target, args, e->line, e->col);
        return emit_ffi_call(g, f, e->as.call.target, args, e->line, e->col);
    }

    bool virtual_call = false;
    if (e->as.call.target && e->as.call.methodSelf &&
        e->as.call.callee->kind == N_MEMBER) {
        Node *recv_node = e->as.call.callee->as.member.object;
        MemberKind mk = e->as.call.callee->as.member.memberKind;
        bool through_super = recv_node->kind == N_THIS && recv_node->as.thisExpr.isSuper;
        // A native method has no generated body, whether it is an instance
        // method or a static one (where the receiver is the class object
        // itself, as in `Date.now()`): ask the receiver's class, which is where
        // the runtime put it.
        bool native_target = e->as.call.target->owner &&
                             e->as.call.target->owner->isNative;
        if (!through_super &&
            (native_target || mk == MK_ABSTRACT || e->as.call.target->overridden))
            virtual_call = true;
    }
    if (virtual_call) {
        // The receiver's real class decides which implementation runs.
        Val recv = emit_expr(g, f, e->as.call.callee->as.member.object);
        Val fast_result;
        if (!has_spread && emit_fast_collection_call(g, f, e, recv, &fast_result))
            return fast_result;
        if (has_spread) {
            Argv argv = emit_argv(g, f, args);
            declare(g, "tandem_obj_call", "i64 (i64, ptr, i32, ptr, i32, i32)");
            char *v = tmp(f);
            emit_call_here(f, e->line, e->col);
            emit(f, "%s = call i64 @tandem_obj_call(i64 %s, ptr @%s, i32 %s, ptr %s, i32 %d, i32 %d)",
                 v, box(f, recv), msg_const(g, e->as.call.callee->as.member.prop),
                 argv.argc, argv.ptr, e->line, e->col);
            Val out = {v, REP_I64};
            return out;
        }
        return emit_cached_obj_call(g, f, recv, e->as.call.callee->as.member.prop,
                                    args, e->line, e->col);
    }

    if (e->as.call.target && !has_spread) {
        FnNode *fn = e->as.call.target;
        char *self;
        if (e->as.call.methodSelf) {
            Val recv = emit_expr(g, f, e->as.call.callee->as.member.object);
            self = box(f, recv);
        } else {
            Val callee_val = emit_expr(g, f, e->as.call.callee);
            self = box(f, callee_val);
        }
        char *v = emit_direct_call(g, f, fn, self, args, e->as.call.methodSelf);
        Val out = {v, REP_I64};
        return out;
    }

    if (e->as.call.callee->kind == N_MEMBER) {
        Node *member = e->as.call.callee;
        // A method call the compiler could not resolve: ask the receiver.
        Val recv = emit_expr(g, f, member->as.member.object);
        if (member->as.member.optional || e->as.call.optional)
            emit_chain_check(f, box(f, recv));
        Val fast_result;
        if (!has_spread && emit_fast_collection_call(g, f, e, recv, &fast_result))
            return fast_result;
        if (has_spread) {
            Argv argv = emit_argv(g, f, args);
            declare(g, "tandem_obj_call", "i64 (i64, ptr, i32, ptr, i32, i32)");
            char *v = tmp(f);
            emit(f, "%s = call i64 @tandem_obj_call(i64 %s, ptr @%s, i32 %s, ptr %s, i32 %d, i32 %d)",
                 v, box(f, recv), msg_const(g, member->as.member.prop),
                 argv.argc, argv.ptr, e->line, e->col);
            Val out = {v, REP_I64};
            return out;
        }
        return emit_cached_obj_call(g, f, recv, member->as.member.prop, args,
                                    e->line, e->col);
    }

    Val callee_val = emit_expr(g, f, e->as.call.callee);
    char *callee = box(f, callee_val);
    if (e->as.call.optional) emit_chain_check(f, callee);
    Argv argv = emit_argv(g, f, args);
    declare(g, "tandem_call", "i64 (i64, i32, ptr, i32, i32)");
    char *v = tmp(f);
    emit_call_here(f, e->line, e->col);
    emit(f, "%s = call i64 @tandem_call(i64 %s, i32 %s, ptr %s, i32 %d, i32 %d)", v,
         callee, argv.argc, argv.ptr, e->line, e->col);
    Val out = {v, REP_I64};
    return out;
}

// Bounds-checked array read, inlined for arrays the compiler can see.
// ---- proven array indices ------------------------------------------------
//
// `for (let i = 0; i < a.length; i++)` makes every `a[i]` in the body provably
// in range, and `a[i - 1]` too once `i` starts above zero. Proving it once per
// loop removes the bounds test and the integrality test from every element
// access in that loop, which is nine of the seventeen instructions an access
// costs.
//
// The proof is only as good as its invalidation, so the body is scanned before
// the loop is emitted. Any assignment or increment of the index, any write to
// the array (which can grow its length), any call that is not a known-pure
// Math function, and any `new`, `await` or `yield` refuses the fact and leaves
// the ordinary checked path in place. A refusal costs nothing but the check.

// ---- a loop's array headers ----------------------------------------------
//
// Every subscript in an edit-distance loop re-reads the array's length and its
// data pointer, because the one element store in the same body may alias them
// and no optimiser here is allowed to assume it does not. Two of those re-reads
// per access are a third of what a cell costs.
//
// A loop that never reassigns a binding and contains no call cannot push to the
// array either, and a bounds-checked element store never grows one, so the
// header is the same at the top of every iteration. Reading it once in the
// preheader is exactly what the C twin of these benchmarks gets from holding a
// pointer across the loop.

// The arrays a loop body subscripts. Missing one costs the hoist and nothing
// else: whether a found array can change is decided by scan_fact, which visits
// every node.
// One array a loop body subscripts, and the range of offsets it is subscripted
// at when the index is that loop's counter.
typedef struct {
    Sym *sym;
    long minoff;
    long maxoff;
    int hits;    // how many subscripts of it the body has
    bool shaped; // every subscript of it in the body is `counter + offset`
} ArrUse;

static void collect_indexed(Node *n, ArrUse *out, int *count, int cap, Sym **decl,
                            int *ndecl, Sym *var) {
    if (!n) return;
    switch (n->kind) {
        case N_INDEX: {
            Node *obj = n->as.index.object;
            if (obj && obj->kind == N_NAME && obj->as.name.sym &&
                obj->as.name.sym->ty && obj->as.name.sym->ty->k == TY_ARRAY) {
                Sym *sym = obj->as.name.sym;
                int at = -1;
                for (int i = 0; i < *count; i++)
                    if (out[i].sym == sym) at = i;
                if (at < 0 && *count < cap) {
                    at = (*count)++;
                    out[at].sym = sym;
                    out[at].minoff = 0;
                    out[at].maxoff = 0;
                    out[at].hits = 0;
                    out[at].shaped = true;
                }
                if (at >= 0) {
                    out[at].hits++;
                    long off = 0;
                    if (var && index_offset(n->as.index.index, var, &off)) {
                        if (off < out[at].minoff) out[at].minoff = off;
                        if (off > out[at].maxoff) out[at].maxoff = off;
                    } else {
                        out[at].shaped = false;
                    }
                }
            }
            collect_indexed(obj, out, count, cap, decl, ndecl, var);
            collect_indexed(n->as.index.index, out, count, cap, decl, ndecl, var);
            break;
        }
        case N_BLOCK:
        case N_ARRAY:
            for (int i = 0; i < n->as.block.items.len; i++)
                collect_indexed(n->as.block.items.data[i], out, count, cap, decl, ndecl, var);
            break;
        case N_EXPR_STMT: collect_indexed(n->as.exprStmt.expr, out, count, cap, decl, ndecl, var); break;
        case N_DECL:
            // A binding the body declares has no value in the preheader, so it
            // can never be hoisted -- `const prev = d[i - 1]` is the one that
            // otherwise reads an uninitialised slot before the loop starts.
            if (n->as.decl.sym && *ndecl < cap) decl[(*ndecl)++] = n->as.decl.sym;
            collect_indexed(n->as.decl.init, out, count, cap, decl, ndecl, var);
            break;
        case N_IF:
            collect_indexed(n->as.ifs.cond, out, count, cap, decl, ndecl, var);
            collect_indexed(n->as.ifs.then, out, count, cap, decl, ndecl, var);
            collect_indexed(n->as.ifs.els, out, count, cap, decl, ndecl, var);
            break;
        case N_WHILE:
            collect_indexed(n->as.whileLoop.cond, out, count, cap, decl, ndecl, var);
            collect_indexed(n->as.whileLoop.body, out, count, cap, decl, ndecl, var);
            break;
        case N_DO_WHILE:
            collect_indexed(n->as.doWhile.body, out, count, cap, decl, ndecl, var);
            collect_indexed(n->as.doWhile.cond, out, count, cap, decl, ndecl, var);
            break;
        case N_FOR:
            collect_indexed(n->as.forLoop.init, out, count, cap, decl, ndecl, var);
            collect_indexed(n->as.forLoop.cond, out, count, cap, decl, ndecl, var);
            collect_indexed(n->as.forLoop.update, out, count, cap, decl, ndecl, var);
            collect_indexed(n->as.forLoop.body, out, count, cap, decl, ndecl, var);
            break;
        case N_FOR_OF:
            collect_indexed(n->as.forOf.iter, out, count, cap, decl, ndecl, var);
            collect_indexed(n->as.forOf.body, out, count, cap, decl, ndecl, var);
            break;
        case N_SWITCH:
            collect_indexed(n->as.switchStmt.disc, out, count, cap, decl, ndecl, var);
            for (int i = 0; i < n->as.switchStmt.cases.len; i++) {
                Node *clause = n->as.switchStmt.cases.data[i];
                collect_indexed(clause->as.caseClause.test, out, count, cap, decl, ndecl, var);
                for (int k = 0; k < clause->as.caseClause.body.len; k++)
                    collect_indexed(clause->as.caseClause.body.data[k], out, count, cap, decl, ndecl, var);
            }
            break;
        case N_RETURN: collect_indexed(n->as.ret.arg, out, count, cap, decl, ndecl, var); break;
        case N_THROW: collect_indexed(n->as.throwStmt.arg, out, count, cap, decl, ndecl, var); break;
        case N_TRY:
            collect_indexed(n->as.tryStmt.body, out, count, cap, decl, ndecl, var);
            collect_indexed(n->as.tryStmt.handler, out, count, cap, decl, ndecl, var);
            collect_indexed(n->as.tryStmt.finalizer, out, count, cap, decl, ndecl, var);
            break;
        case N_BINARY:
            collect_indexed(n->as.binary.left, out, count, cap, decl, ndecl, var);
            collect_indexed(n->as.binary.right, out, count, cap, decl, ndecl, var);
            break;
        case N_LOGICAL:
            collect_indexed(n->as.logical.left, out, count, cap, decl, ndecl, var);
            collect_indexed(n->as.logical.right, out, count, cap, decl, ndecl, var);
            break;
        case N_TERNARY:
            collect_indexed(n->as.ternary.cond, out, count, cap, decl, ndecl, var);
            collect_indexed(n->as.ternary.then, out, count, cap, decl, ndecl, var);
            collect_indexed(n->as.ternary.els, out, count, cap, decl, ndecl, var);
            break;
        case N_MEMBER: collect_indexed(n->as.member.object, out, count, cap, decl, ndecl, var); break;
        case N_CALL:
            collect_indexed(n->as.call.callee, out, count, cap, decl, ndecl, var);
            for (int i = 0; i < n->as.call.args.len; i++)
                collect_indexed(n->as.call.args.data[i], out, count, cap, decl, ndecl, var);
            break;
        case N_NEW:
            for (int i = 0; i < n->as.newExpr.args.len; i++)
                collect_indexed(n->as.newExpr.args.data[i], out, count, cap, decl, ndecl, var);
            break;
        case N_AWAIT: collect_indexed(n->as.awaitExpr.arg, out, count, cap, decl, ndecl, var); break;
        case N_YIELD: collect_indexed(n->as.yieldExpr.arg, out, count, cap, decl, ndecl, var); break;
        case N_ASSIGN:
            collect_indexed(n->as.assign.target, out, count, cap, decl, ndecl, var);
            collect_indexed(n->as.assign.value, out, count, cap, decl, ndecl, var);
            break;
        case N_UNARY: collect_indexed(n->as.unary.arg, out, count, cap, decl, ndecl, var); break;
        case N_POSTFIX: collect_indexed(n->as.postfix.arg, out, count, cap, decl, ndecl, var); break;
        case N_SPREAD: collect_indexed(n->as.spread.arg, out, count, cap, decl, ndecl, var); break;
        case N_BORROW: collect_indexed(n->as.borrow.expr, out, count, cap, decl, ndecl, var); break;
        case N_OPT_CHAIN: collect_indexed(n->as.optChain.expr, out, count, cap, decl, ndecl, var); break;
        case N_AS: collect_indexed(n->as.asExpr.expr, out, count, cap, decl, ndecl, var); break;
        case N_TEMPLATE:
            for (int i = 0; i < n->as.templateLit.parts.len; i++)
                collect_indexed(n->as.templateLit.parts.data[i], out, count, cap, decl, ndecl, var);
            break;
        case N_OBJECT:
            for (int i = 0; i < n->as.objectLit.values.len; i++)
                collect_indexed(n->as.objectLit.values.data[i], out, count, cap, decl, ndecl, var);
            break;
        case N_CHECK: collect_indexed(n->as.check.expr, out, count, cap, decl, ndecl, var); break;
        case N_INSTANCEOF:
            collect_indexed(n->as.instanceOf.value, out, count, cap, decl, ndecl, var);
            collect_indexed(n->as.instanceOf.clsExpr, out, count, cap, decl, ndecl, var);
            break;
        case N_SUPER_CALL:
            for (int i = 0; i < n->as.superCall.args.len; i++)
                collect_indexed(n->as.superCall.args.data[i], out, count, cap, decl, ndecl, var);
            break;
        case N_LABEL: collect_indexed(n->as.label.stmt, out, count, cap, decl, ndecl, var); break;
        case N_DEFER: collect_indexed(n->as.deferStmt.body, out, count, cap, decl, ndecl, var); break;
        case N_DESTRUCTURE:
            for (int i = 0; i < n->as.destructure.items.len; i++)
                collect_indexed(n->as.destructure.items.data[i], out, count, cap, decl,
                                ndecl, var);
            break;
        default: break;
    }
}

// Loads the header of every subscripted array the loop body cannot change,
// into the block being emitted now -- the loop's preheader.
static void hoist_array_headers(IRGen *g, FnEmitter *f, Node *body, Sym *var) {
    ArrUse uses[8];
    Sym *decl[8];
    int count = 0;
    int ndecl = 0;
    int cap = (int)(sizeof f->headers / sizeof f->headers[0]) - f->nheaders;
    if (cap > (int)(sizeof uses / sizeof uses[0])) cap = (int)(sizeof uses / sizeof uses[0]);
    if (cap <= 0) return;
    collect_indexed(body, uses, &count, cap, decl, &ndecl, var);
    for (int i = 0; i < count; i++) {
        Sym *sym = uses[i].sym;
        bool local = false;
        for (int k = 0; k < ndecl; k++)
            if (decl[k] == sym) local = true;
        if (local) continue;
        // A module binding is read through the namespace object, which can
        // panic; only a local slot is free to read ahead of the loop.
        if (sym->needsGlobal || sym->captured) continue;
        // FACT_BAD_VAR here is a reassignment of the binding and FACT_BAD_CALL
        // any call that could push. `scan_fact`'s third argument is the array a
        // store has to refuse for, and NULL means "no store can reach it", so an
        // element store leaves the header alone, as it should.
        unsigned flags = 0;
        scan_fact(body, sym, NULL, &flags);
        if (flags & (FACT_BAD_VAR | FACT_BAD_CALL)) continue;
        Val value = read_sym(g, f, sym);
        char *arr = as_ptr(f, box(f, value));
        char *len_slot = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", len_slot, arr, OFF_ARR_LEN);
        char *len = tmp(f);
        emit(f, "%s = load i32, ptr %s, align 4", len, len_slot);
        char *len_d = tmp(f);
        emit(f, "%s = uitofp i32 %s to double", len_d, len);
        char *data_slot = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", data_slot, arr, OFF_ARR_DATA);
        char *data = tmp(f);
        emit(f, "%s = load ptr, ptr %s, align 8", data, data_slot);
        int at = f->nheaders++;
        f->headers[at].sym = sym;
        f->headers[at].len = len;
        f->headers[at].len_d = len_d;
        f->headers[at].data = data;
        f->headers[at].minoff = uses[i].minoff;
        f->headers[at].maxoff = uses[i].maxoff;
        f->headers[at].hits = uses[i].hits;
        f->headers[at].shaped = uses[i].shaped;
    }
}

// A closure in the function can rebind the string after the loop starts, and a
// closure is not tracked through the name it captures, so its presence anywhere
// in the function refuses the hoist. Conservative on purpose: a function that
// defines any closure gets the call it had before.
static bool body_defines_a_closure(Node *body) {
    if (!body || body->kind != N_BLOCK) return false;
    for (int i = 0; i < body->as.block.items.len; i++) {
        Node *st = body->as.block.items.data[i];
        if (st->kind == N_FN || st->kind == N_FN_DECL || st->kind == N_CLASS_DECL)
            return true;
    }
    return false;
}

// ---- a string's length, loaded once ---------------------------------------
//
// `for (let i = 0; i < s.length; i++)` asks the runtime for the string's
// code-point count on every pass: `tandem_str_cp_length` is a call, and a
// million-character walk wrote a million of them. A string is immutable, so the
// only way that count can move under the loop is the *name* being rebound, a
// method call on it, or the name being handed to a call that does either --
// exactly the refusals the array header hoist makes, because it is the same
// question asked of a value that cannot be written through. Where none of them
// happens, the count is loaded once in the preheader and the condition reads a
// slot.
static void hoist_string_lengths(IRGen *g, FnEmitter *f, Node *loop) {
    if (!loop || loop->kind != N_FOR || !loop->as.forLoop.cond) return;
    if (f->nstrlens == (int)(sizeof f->strlens / sizeof f->strlens[0])) return;
    Node *cond = loop->as.forLoop.cond;
    if (cond->kind != N_BINARY) return;
    if (cond->as.binary.op != OP_LT && cond->as.binary.op != OP_LE) return;
    Node *left = cond->as.binary.left;
    Node *right = cond->as.binary.right;
    if (!left || left->kind != N_NAME || !left->as.name.sym) return;
    if (!right || right->kind != N_MEMBER || right->as.member.lengthOf != 1) return;
    Node *obj = right->as.member.object;
    if (!obj || obj->kind != N_NAME || !obj->as.name.sym) return;
    Sym *str = obj->as.name.sym;
    // `lengthOf == 1` is the code-point count, which only a string has; the
    // array's length is lengthOf == 2 and is hoisted with its header.
    if (str->needsGlobal || str->captured) return;
    // A string is immutable, so a method call on it cannot change what the name
    // means -- `s.charCodeAt(i)` is a read. The only way the count moves under
    // the loop is the name being rebound, so that is what has to be refused:
    // an assignment or an increment of it (FACT_BAD_VAR with a null array, which
    // is the question "can this rewrite the value", not "can this write through
    // it"), and any closure in the function, which can rebind it later.
    // FACT_BAD_CALL is deliberately ignored: `scan_fact` raises it for every
    // call that is not a pure Math one, and a call on an immutable string cannot
    // rebind the name that holds it.
    // The body, the update and the condition all run inside the loop, and any
    // of them can rebind the name: `for (let i = 0; i < s.length; s = next)`
    // would otherwise compare a length loaded before the loop against a string
    // the loop itself replaced, which is a wrong answer rather than a missed
    // optimisation.
    unsigned flags = 0;
    scan_fact(loop->as.forLoop.body, str, NULL, &flags);
    if (flags & FACT_BAD_VAR) return;
    if (loop->as.forLoop.update) {
        unsigned uflags = 0;
        scan_fact(loop->as.forLoop.update, str, NULL, &uflags);
        if (uflags & FACT_BAD_VAR) return;
    }
    unsigned cflags = 0;
    scan_fact(cond, str, NULL, &cflags);
    if (cflags & FACT_BAD_VAR) return;
    if (body_defines_a_closure(f->fn ? f->fn->body : NULL)) return;
    Val value = read_sym(g, f, str);
    char *obj_v = box(f, value);
    declare(g, "tandem_str_cp_length", "double (i64)");
    char *len_d = tmp(f);
    emit(f, "%s = call double @tandem_str_cp_length(i64 %s)", len_d, obj_v);
    int at = f->nstrlens++;
    f->strlens[at].sym = str;
    f->strlens[at].len_d = len_d;
}

// The header a loop hoisted for this string, or NULL.
static bool str_head_lookup(FnEmitter *f, Sym *sym, int *at) {
    for (int i = f->nstrheads - 1; i >= 0; i--) {
        if (f->strheads[i].sym == sym) {
            if (at) *at = i;
            return true;
        }
    }
    return false;
}

// The constant this index adds to the loop's own counter, when the index is
// exactly `counter`, `counter + k` or `counter - k`. Anything else -- two
// counters, a product, a call -- is not bounded by the loop's range alone.
static bool index_offset_from(Node *idx, Sym *counter, long *off) {
    if (!idx || !counter) return false;
    if (idx->kind == N_NAME && idx->as.name.sym == counter) {
        *off = 0;
        return true;
    }
    if (idx->kind == N_BINARY &&
        (idx->as.binary.op == OP_ADD || idx->as.binary.op == OP_SUB)) {
        Node *l = idx->as.binary.left;
        Node *r = idx->as.binary.right;
        if (l && r && l->kind == N_NAME && l->as.name.sym == counter &&
            r->kind == N_NUM) {
            long k = (long)r->as.num.value;
            if ((double)k != r->as.num.value) return false;
            *off = idx->as.binary.op == OP_SUB ? -k : k;
            return true;
        }
    }
    return false;
}

// What one loop's body hands the hoist: the strings it subscripts, and the
// symbols it declares. A string declared in the body does not exist in the
// preheader, so it must not be a candidate -- reading it there would load an
// uninitialised slot and hand the loop a pointer nobody wrote.
typedef struct {
    Sym *subs[8];
    int nsubs;
    // The index expression of every string subscript, so a guard can prove a
    // domain the body would otherwise test per iteration.
    Node *idxs[8];
    Sym *idxsym[8];
    int nidxs;
    // String literals the body subscripts: no binding, so nothing to prove.
    Node *lits[4];
    int nlits;
    Sym *declared[8];
    int ndeclared;
    bool ok;
} StrScan;

static bool strs_has(Sym **list, int n, Sym *sym) {
    for (int i = 0; i < n; i++)
        if (list[i] == sym) return true;
    return false;
}

// The walk is a whitelist on purpose: a node kind it does not know stops the
// whole hoist rather than being skipped, because a missed subscript is a missed
// opportunity while a missed *rebinding* would be a stale header. The rebound
// question itself is `scan_fact`'s, which does walk everything.
static void collect_str_subscripts(Node *n, StrScan *sc) {
    if (!n || !sc->ok) return;
    switch (n->kind) {
        case N_NUM:
        case N_STR:
        case N_NAME:
        case N_EMPTY:
        case N_FN_DECL:
        case N_CLASS_DECL:
        case N_IFACE_DECL:
        case N_TYPE_ALIAS:
            return;
        case N_INDEX: {
            Node *obj = n->as.index.object;
            if (is_string_index(n) && obj && obj->kind == N_STR &&
                sc->nlits < (int)(sizeof sc->lits / sizeof sc->lits[0])) {
                int seen = 0;
                for (int i = 0; i < sc->nlits; i++)
                    if (sc->lits[i] == obj) seen = 1;
                if (!seen) sc->lits[sc->nlits++] = obj;
            }
            if (is_string_index(n) && obj && obj->kind == N_NAME && obj->as.name.sym) {
                Sym *sym = obj->as.name.sym;
                if (!strs_has(sc->subs, sc->nsubs, sym)) {
                    if (sc->nsubs == (int)(sizeof sc->subs / sizeof sc->subs[0])) {
                        sc->ok = false;
                        return;
                    }
                    sc->subs[sc->nsubs++] = sym;
                }
                if (sc->nidxs < (int)(sizeof sc->idxs / sizeof sc->idxs[0])) {
                    sc->idxs[sc->nidxs] = n->as.index.index;
                    sc->idxsym[sc->nidxs++] = sym;
                }
            }
            collect_str_subscripts(n->as.index.index, sc);
            return;
        }
        case N_BINARY:
            collect_str_subscripts(n->as.binary.left, sc);
            collect_str_subscripts(n->as.binary.right, sc);
            return;
        case N_UNARY:
            collect_str_subscripts(n->as.unary.arg, sc);
            return;
        case N_POSTFIX:
            collect_str_subscripts(n->as.postfix.arg, sc);
            return;
        case N_MEMBER:
            collect_str_subscripts(n->as.member.object, sc);
            return;
        case N_CALL:
            if (n->as.call.methodId == 11 /* M_STR_CHARCODE */ &&
                n->as.call.callee && n->as.call.callee->kind == N_MEMBER) {
                Node *obj = n->as.call.callee->as.member.object;
                if (obj && obj->kind == N_NAME && obj->as.name.sym) {
                    Sym *sym = obj->as.name.sym;
                    if (!strs_has(sc->subs, sc->nsubs, sym)) {
                        if (sc->nsubs == (int)(sizeof sc->subs / sizeof sc->subs[0])) {
                            sc->ok = false;
                            return;
                        }
                        sc->subs[sc->nsubs++] = sym;
                    }
                }
            }
            collect_str_subscripts(n->as.call.callee, sc);
            for (int i = 0; i < n->as.call.args.len; i++)
                collect_str_subscripts(n->as.call.args.data[i], sc);
            return;
        case N_ASSIGN:
            collect_str_subscripts(n->as.assign.target, sc);
            collect_str_subscripts(n->as.assign.value, sc);
            return;
        case N_EXPR_STMT:
            collect_str_subscripts(n->as.exprStmt.expr, sc);
            return;
        case N_DECL:
            if (n->as.decl.sym && !strs_has(sc->declared, sc->ndeclared, n->as.decl.sym)) {
                if (sc->ndeclared == (int)(sizeof sc->declared / sizeof sc->declared[0])) {
                    sc->ok = false;
                    return;
                }
                sc->declared[sc->ndeclared++] = n->as.decl.sym;
            }
            collect_str_subscripts(n->as.decl.init, sc);
            return;
        case N_BLOCK:
            for (int i = 0; i < n->as.block.items.len; i++)
                collect_str_subscripts(n->as.block.items.data[i], sc);
            return;
        case N_IF:
            collect_str_subscripts(n->as.ifs.cond, sc);
            collect_str_subscripts(n->as.ifs.then, sc);
            collect_str_subscripts(n->as.ifs.els, sc);
            return;
        case N_TERNARY:
            collect_str_subscripts(n->as.ternary.cond, sc);
            collect_str_subscripts(n->as.ternary.then, sc);
            collect_str_subscripts(n->as.ternary.els, sc);
            return;
        case N_LOGICAL:
            collect_str_subscripts(n->as.logical.left, sc);
            collect_str_subscripts(n->as.logical.right, sc);
            return;
        case N_WHILE:
            collect_str_subscripts(n->as.whileLoop.cond, sc);
            collect_str_subscripts(n->as.whileLoop.body, sc);
            return;
        case N_DO_WHILE:
            collect_str_subscripts(n->as.doWhile.body, sc);
            collect_str_subscripts(n->as.doWhile.cond, sc);
            return;
        case N_FOR:
            collect_str_subscripts(n->as.forLoop.init, sc);
            collect_str_subscripts(n->as.forLoop.cond, sc);
            collect_str_subscripts(n->as.forLoop.update, sc);
            collect_str_subscripts(n->as.forLoop.body, sc);
            return;
        case N_FOR_OF:
            collect_str_subscripts(n->as.forOf.iter, sc);
            collect_str_subscripts(n->as.forOf.body, sc);
            return;
        case N_SWITCH:
            collect_str_subscripts(n->as.switchStmt.disc, sc);
            for (int i = 0; i < n->as.switchStmt.cases.len; i++) {
                Node *clause = n->as.switchStmt.cases.data[i];
                collect_str_subscripts(clause->as.caseClause.test, sc);
                for (int k = 0; k < clause->as.caseClause.body.len; k++)
                    collect_str_subscripts(clause->as.caseClause.body.data[k], sc);
            }
            return;
        case N_RETURN:
            collect_str_subscripts(n->as.ret.arg, sc);
            return;
        case N_THROW:
            collect_str_subscripts(n->as.throwStmt.arg, sc);
            return;
        case N_TRY:
            collect_str_subscripts(n->as.tryStmt.body, sc);
            collect_str_subscripts(n->as.tryStmt.handler, sc);
            collect_str_subscripts(n->as.tryStmt.finalizer, sc);
            return;
        case N_LABEL:
            collect_str_subscripts(n->as.label.stmt, sc);
            return;
        case N_DEFER:
            collect_str_subscripts(n->as.deferStmt.body, sc);
            return;
        case N_BOOL:
        case N_NULL:
        case N_UNDEF:
        case N_BREAK:
        case N_CONTINUE:
            return;
        case N_ARRAY:
            for (int i = 0; i < n->as.block.items.len; i++)
                collect_str_subscripts(n->as.block.items.data[i], sc);
            return;
        case N_AS:
            collect_str_subscripts(n->as.asExpr.expr, sc);
            return;
        case N_CHECK:
            collect_str_subscripts(n->as.check.expr, sc);
            return;
        default:
            sc->ok = false;
            return;
    }
}

// The header of every string this loop subscripts, loaded once in the
// preheader. A string is immutable, so nothing in the loop can change its
// length, its ASCII flag or where its bytes are; the only way the name stops
// meaning the same string is a rebinding, which `scan_fact` answers for the
// body, the update and the condition alike, or a declaration inside the body,
// which the scan above refuses because the symbol does not exist yet here.
// Whether a string subscript does not depend on the loop counter at all: its
// index is a name or that name plus a literal, the name is not written by the
// loop, and the value is stable across the loop. Such an index can be tested
// once in the loop's guard instead of on every iteration.
static bool index_loop_invariant(FnEmitter *f, Node *idx, Sym *counter,
                                 Node *body, Node *update) {
    if (!idx) return false;
    Sym *sym = NULL;
    if (idx->kind == N_NAME) {
        sym = idx->as.name.sym;
    } else if (idx->kind == N_BINARY &&
               (idx->as.binary.op == OP_ADD || idx->as.binary.op == OP_SUB) &&
               idx->as.binary.left && idx->as.binary.left->kind == N_NAME &&
               idx->as.binary.right && idx->as.binary.right->kind == N_NUM) {
        sym = idx->as.binary.left->as.name.sym;
    }
    if (!sym || sym == counter) return false;
    if (sym->captured || sym->needsGlobal) return false;
    unsigned flags = 0;
    scan_fact(body, sym, NULL, &flags);
    if (update) scan_fact(update, sym, NULL, &flags);
    if (flags & (FACT_BAD_VAR | FACT_BAD_CALL)) return false;
    return true;
}

static void hoist_string_headers(IRGen *g, FnEmitter *f, Node *st) {
    // A closure in the body is what the scan cannot see through, so that is what
    // is refused -- not module scope. A loop at the top of a file is emitted into
    // the module's initialiser, which has no FnNode of its own, and it is the
    // shape most programs actually write: a `const text = "..."` at the top of
    // the file, read in a loop.
    if (f->fn ? body_defines_a_closure(f->fn->body)
              : body_defines_a_closure(st->as.forLoop.body))
        return;
    Node *body = st->as.forLoop.body;
    if (!body) return;
    if (f->nstrheads == (int)(sizeof f->strheads / sizeof f->strheads[0])) return;
    StrScan sc = {0};
    sc.ok = true;
    collect_str_subscripts(body, &sc);
    if (st->as.forLoop.update) collect_str_subscripts(st->as.forLoop.update, &sc);
    if (!sc.ok) return;
    Node *cond = st->as.forLoop.cond;
    for (int i = 0; i < sc.nsubs; i++) {
        Sym *sym = sc.subs[i];
        // A module-level binding is read through its namespace object, so its
        // value is not the loop's to trust -- unless the binding cannot change:
        // a `const` that nothing in the program assigns. Then the string, and
        // its header with it, is the same object on every iteration, exactly as
        // a parameter's is. A `let` is refused however it is used, because a
        // write from anywhere would leave the loop reading a stale length.
        if (sym->needsGlobal && !(sym->isConst && !sym->mutable_)) continue;
        if (sym->captured) continue;
        if (strs_has(sc.declared, sc.ndeclared, sym)) continue;
        int already = -1;
        if (str_head_lookup(f, sym, &already)) continue;
        if (f->nstrheads == (int)(sizeof f->strheads / sizeof f->strheads[0])) return;
        unsigned flags = 0;
        scan_fact(body, sym, NULL, &flags);
        if (flags & FACT_BAD_VAR) continue;
        if (st->as.forLoop.update) {
            unsigned uf = 0;
            scan_fact(st->as.forLoop.update, sym, NULL, &uf);
            if (uf & FACT_BAD_VAR) continue;
        }
        if (cond) {
            unsigned cf = 0;
            scan_fact(cond, sym, NULL, &cf);
            if (cf & FACT_BAD_VAR) continue;
        }
        int at = f->nstrheads++;
        f->strheads[at].sym = sym;
        Val value = read_sym(g, f, sym);
        // A short string lives in the value and has no header to load, so the
        // preheader boxes it into a heap copy once and the loop's reads use
        // that copy's bytes; a heap string comes back unchanged.
        declare(g, "tandem_str_materialize", "i64 (i64)");
        char *hv = tmp(f);
        emit(f, "%s = call i64 @tandem_str_materialize(i64 %s)", hv,
             box(f, value));
        char *ptr = as_ptr(f, hv);
        f->strheads[at].ptr = ptr;
        char *len_slot = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", len_slot, ptr, OFF_STR_LEN);
        char *len = tmp(f);
        emit(f, "%s = load i32, ptr %s, align 4", len, len_slot);
        f->strheads[at].len = len;
        char *len_d = tmp(f);
        emit(f, "%s = uitofp i32 %s to double", len_d, len);
        f->strheads[at].len_d = len_d;
        char *data = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", data, ptr, STR_HEADER_BYTES);
        f->strheads[at].data = data;
        char *cap_slot = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", cap_slot, ptr, OFF_STR_CAP);
        char *cap = tmp(f);
        emit(f, "%s = load i32, ptr %s, align 4", cap, cap_slot);
        char *bits = tmp(f);
        emit(f, "%s = and i32 %s, %u", bits, cap, (unsigned)STR_ASCII);
        char *ascii = tmp(f);
        emit(f, "%s = icmp ne i32 %s, 0", ascii, bits);
        f->strheads[at].ascii = ascii;
    }
    // The shape of each subscript, for the guard: a string read at `i - 1` in a
    // loop over `i` has a domain the loop's own range can prove, exactly like an
    // array's. Recorded here because the header above is what the proof needs.
    Sym *counter = NULL;
    if (st->as.forLoop.init && st->as.forLoop.init->kind == N_DECL)
        counter = st->as.forLoop.init->as.decl.sym;
    for (int i = 0; i < sc.nidxs; i++) {
        if (f->nstrsubs == (int)(sizeof f->strsubs / sizeof f->strsubs[0])) return;
        int at = -1;
        if (!sc.idxsym[i] || !str_head_lookup(f, sc.idxsym[i], &at)) continue;
        int slot = f->nstrsubs++;
        f->strsubs[slot].index = sc.idxs[i];
        f->strsubs[slot].sym = sc.idxsym[i];
        f->strsubs[slot].off = 0;
        f->strsubs[slot].shaped = index_offset_from(sc.idxs[i], counter,
                                                    &f->strsubs[slot].off);
        f->strsubs[slot].invariant =
            !f->strsubs[slot].shaped &&
            index_loop_invariant(f, sc.idxs[i], counter, body,
                                 st->as.forLoop.update);
    }
    // A literal cannot be rebound and its bytes are the program's, so its header
    // needs no proof at all -- only somewhere to live that the loop cannot see.
    for (int i = 0; i < sc.nlits; i++) {
        if (sc.lits[i]->as.str.len <= SSTR_MAX) continue;
        char *have_len = NULL, *have_data = NULL, *have_ascii = NULL;
        if (str_lit_lookup(f, sc.lits[i], &have_len, &have_data, &have_ascii, NULL))
            continue;
        if (f->nstrlits == (int)(sizeof f->strlits / sizeof f->strlits[0])) return;
        int slot = f->nstrlits++;
        f->strlits[slot].lit = sc.lits[i];
        // An ASCII literal's byte count is its code-point count, so its length is
        // a constant of the program and the domain test can be folded against it.
        f->strlits[slot].known = -1;
        if (sc.lits[i]->as.str.value) {
            long n = (long)sc.lits[i]->as.str.len;
            bool ascii = true;
            for (long b = 0; b < n; b++)
                if ((unsigned char)sc.lits[i]->as.str.value[b] >= 0x80) ascii = false;
            if (ascii) f->strlits[slot].known = n;
        }
        Val value = emit_expr(g, f, sc.lits[i]);
        char *ptr = as_ptr(f, box(f, value));
        f->strlits[slot].ptr = ptr;
        char *len_slot = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", len_slot, ptr, OFF_STR_LEN);
        char *len = tmp(f);
        emit(f, "%s = load i32, ptr %s, align 4", len, len_slot);
        char *len_d = tmp(f);
        emit(f, "%s = uitofp i32 %s to double", len_d, len);
        f->strlits[slot].len_d = len_d;
        char *data = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", data, ptr, STR_HEADER_BYTES);
        f->strlits[slot].data = data;
        char *cap_slot = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", cap_slot, ptr, OFF_STR_CAP);
        char *cap = tmp(f);
        emit(f, "%s = load i32, ptr %s, align 4", cap, cap_slot);
        char *bits = tmp(f);
        emit(f, "%s = and i32 %s, %u", bits, cap, (unsigned)STR_ASCII);
        char *ascii = tmp(f);
        emit(f, "%s = icmp ne i32 %s, 0", ascii, bits);
        f->strlits[slot].ascii = ascii;
    }
}

// The hoisted header of a string literal, when the loop subscripts this one.
static bool str_lit_lookup(FnEmitter *f, Node *lit, char **len_d, char **data,
                           char **ascii, long *known) {
    if (!lit) return false;
    for (int i = f->nstrlits - 1; i >= 0; i--) {
        if (f->strlits[i].lit != lit) continue;
        *len_d = f->strlits[i].len_d;
        *data = f->strlits[i].data;
        *ascii = f->strlits[i].ascii;
        if (known) *known = f->strlits[i].known;
        return true;
    }
    return false;
}

// Whether the loop this access is inside proved it in range before the loop
// started, which is the only case that needs no test at all.
static bool index_is_guarded(FnEmitter *f, Node *e) {
    Node *obj = e->as.index.object;
    if (!obj || obj->kind != N_NAME || !obj->as.name.sym) return false;
    return array_unchecked(f, obj->as.name.sym);
}

// The hoisted header for this access, or false when the loop could not prove
// one and the caller has to load it.
static bool hoisted_header(FnEmitter *f, Node *e, char **len, char **len_d,
                           char **data) {
    Node *obj = e->as.index.object;
    if (!obj || obj->kind != N_NAME || !obj->as.name.sym) return false;
    for (int i = f->nheaders - 1; i >= 0; i--) {
        if (f->headers[i].sym != obj->as.name.sym) continue;
        *len = f->headers[i].len;
        *len_d = f->headers[i].len_d;
        *data = f->headers[i].data;
        return true;
    }
    return false;
}


// ---- whole-number induction variables ------------------------------------
//
// A subscript into a number array is tested twice: once on the doubles, because
// converting a value outside the integer range is poison, and once on the
// converted integer, because a fractional index would read its neighbour's
// slot. A loop counter that started at a whole number and has only ever been
// stepped by a whole one cannot be fractional, so the second test is dead
// weight in the loop that reads a matrix hardest: three instructions and a
// branch per access.

// Whether `e` is one of the loop counters this nest proved whole, or such a
// counter plus or minus a whole literal.
static bool index_is_whole(FnEmitter *f, Node *e) {
    if (!e) return false;
    if (e->kind == N_NAME) {
        Sym *sym = e->as.name.sym;
        for (int i = f->nwholes - 1; i >= 0; i--)
            if (f->wholes[i].var == sym) return true;
        return false;
    }
    if (e->kind == N_BINARY &&
        (e->as.binary.op == OP_ADD || e->as.binary.op == OP_SUB)) {
        Node *left = e->as.binary.left;
        Node *right = e->as.binary.right;
        if (!right || right->kind != N_NUM) return false;
        double v = right->as.num.value;
        if (v != (double)(long long)v) return false;
        return index_is_whole(f, left);
    }
    return false;
}

// The lowest value a whole expression can take, when this nest knows one.
// `i + 1` inside `for (let i = 0; ...)` cannot go below one.
static bool whole_lo(FnEmitter *f, Node *e, long *lo) {
    if (!e) return false;
    if (e->kind == N_NUM) {
        double v = e->as.num.value;
        if (v != (double)(long)v) return false;
        *lo = (long)v;
        return true;
    }
    if (e->kind == N_NAME) {
        for (int i = f->nwholes - 1; i >= 0; i--) {
            if (f->wholes[i].var != e->as.name.sym) continue;
            *lo = f->wholes[i].lo;
            return true;
        }
        return false;
    }
    if (e->kind == N_BINARY &&
        (e->as.binary.op == OP_ADD || e->as.binary.op == OP_SUB)) {
        Node *right = e->as.binary.right;
        if (!right || right->kind != N_NUM) return false;
        double v = right->as.num.value;
        if (v != (double)(long)v) return false;
        long base;
        if (!whole_lo(f, e->as.binary.left, &base)) return false;
        *lo = e->as.binary.op == OP_ADD ? base + (long)v : base - (long)v;
        return true;
    }
    return false;
}

// `for (let i = <whole>; ...; i++)` whose body never assigns `i` holds a whole
// number throughout. `<whole>` is a literal, or another counter this nest has
// already proved plus or minus a literal -- `for (let j = i + 1; ...)`.
static void whole_var_push(FnEmitter *f, Node *loop) {
    if (f->nwholes == (int)(sizeof f->wholes / sizeof f->wholes[0])) return;
    Node *init = loop->as.forLoop.init;
    Node *update = loop->as.forLoop.update;
    if (!init || init->kind != N_DECL || !init->as.decl.sym) return;
    Sym *sym = init->as.decl.sym;
    // A counter in a heap cell can be written by a closure this scan cannot see.
    if (sym->captured || sym->needsGlobal) return;
    Node *start = init->as.decl.init;
    if (!start) return;
    bool whole_start;
    if (start->kind == N_NUM) {
        whole_start = start->as.num.value == (double)(long long)start->as.num.value;
    } else {
        whole_start = index_is_whole(f, start);
    }
    if (!whole_start) return;
    // `i++` or `i += <whole literal>`; `++i` too.
    bool steps = false;
    if (update && update->kind == N_POSTFIX && update->as.postfix.op == OP_INC &&
        update->as.postfix.arg && update->as.postfix.arg->kind == N_NAME &&
        update->as.postfix.arg->as.name.sym == sym)
        steps = true;
    if (!steps && update && update->kind == N_UNARY &&
        (update->as.unary.op == OP_INC || update->as.unary.op == OP_DEC) &&
        update->as.unary.arg && update->as.unary.arg->kind == N_NAME &&
        update->as.unary.arg->as.name.sym == sym)
        steps = true;
    if (!steps && update && update->kind == N_ASSIGN && update->as.assign.compound &&
        update->as.assign.target && update->as.assign.target->kind == N_NAME &&
        update->as.assign.target->as.name.sym == sym && update->as.assign.value &&
        update->as.assign.value->kind == N_NUM) {
        double v = update->as.assign.value->as.num.value;
        steps = v == (double)(long long)v;
    }
    if (!steps) return;
    unsigned flags = 0;
    scan_fact(loop->as.forLoop.body, sym, NULL, &flags);
    if (flags & (FACT_BAD_VAR | FACT_BAD_CALL)) return;
    long lo = 0;
    if (!whole_lo(f, start, &lo)) return;
    f->wholes[f->nwholes].var = sym;
    f->wholes[f->nwholes].lo = lo;
    f->nwholes++;
}

// How many subscripts in a body read `sym + offset`. The integer mirror costs
// an increment of its own, so it is only worth making for a loop that converts
// the counter in several places; a body that reads one array once was already
// paying one conversion.
static int count_whole_subscripts(Node *n, Sym *sym) {
    if (!n) return 0;
    int count = 0;
    switch (n->kind) {
        case N_INDEX: {
            long off = 0;
            if (n->as.index.index && index_offset(n->as.index.index, sym, &off))
                count++;
            count += count_whole_subscripts(n->as.index.object, sym);
            count += count_whole_subscripts(n->as.index.index, sym);
            return count;
        }
        case N_BINARY:
            return count_whole_subscripts(n->as.binary.left, sym) +
                   count_whole_subscripts(n->as.binary.right, sym);
        case N_LOGICAL:
            return count_whole_subscripts(n->as.logical.left, sym) +
                   count_whole_subscripts(n->as.logical.right, sym);
        case N_UNARY:
            return count_whole_subscripts(n->as.unary.arg, sym);
        case N_POSTFIX:
            return count_whole_subscripts(n->as.postfix.arg, sym);
        case N_TERNARY:
            return count_whole_subscripts(n->as.ternary.cond, sym) +
                   count_whole_subscripts(n->as.ternary.then, sym) +
                   count_whole_subscripts(n->as.ternary.els, sym);
        case N_ASSIGN:
            return count_whole_subscripts(n->as.assign.target, sym) +
                   count_whole_subscripts(n->as.assign.value, sym);
        case N_CALL: {
            count = count_whole_subscripts(n->as.call.callee, sym);
            for (int i = 0; i < n->as.call.args.len; i++)
                count += count_whole_subscripts(n->as.call.args.data[i], sym);
            return count;
        }
        case N_MEMBER:
            return count_whole_subscripts(n->as.member.object, sym);
        case N_DECL:
            return count_whole_subscripts(n->as.decl.init, sym);
        case N_EXPR_STMT:
            return count_whole_subscripts(n->as.exprStmt.expr, sym);
        case N_RETURN:
            return count_whole_subscripts(n->as.ret.arg, sym);
        case N_BLOCK:
        case N_ARRAY:
            for (int i = 0; i < n->as.block.items.len; i++)
                count += count_whole_subscripts(n->as.block.items.data[i], sym);
            return count;
        case N_IF:
            return count_whole_subscripts(n->as.ifs.cond, sym) +
                   count_whole_subscripts(n->as.ifs.then, sym) +
                   count_whole_subscripts(n->as.ifs.els, sym);
        default:
            return 0;
    }
}

// Create the integer mirror for a whole counter when the loop steps it by a
// whole literal, and emit its initial store in the loop's preheader.
static void shadow_var_push(IRGen *g, FnEmitter *f, Node *loop) {
    if (f->nshadows == (int)(sizeof f->shadows / sizeof f->shadows[0])) return;
    Node *init = loop->as.forLoop.init;
    Node *update = loop->as.forLoop.update;
    if (!init || init->kind != N_DECL || !init->as.decl.sym) return;
    Sym *sym = init->as.decl.sym;
    if (sym->captured || sym->needsGlobal) return;
    Node *start = init->as.decl.init;
    if (!start) return;
    bool whole_start = start->kind == N_NUM
                           ? start->as.num.value ==
                                 (double)(long long)start->as.num.value
                           : index_is_whole(f, start);
    if (!whole_start) return;
    long step = 0;
    if (update && update->kind == N_POSTFIX && update->as.postfix.op == OP_INC &&
        update->as.postfix.arg && update->as.postfix.arg->kind == N_NAME &&
        update->as.postfix.arg->as.name.sym == sym) {
        step = 1;
    } else if (update && update->kind == N_POSTFIX &&
               update->as.postfix.op == OP_DEC &&
               update->as.postfix.arg && update->as.postfix.arg->kind == N_NAME &&
               update->as.postfix.arg->as.name.sym == sym) {
        step = -1;
    } else if (update && update->kind == N_UNARY &&
               (update->as.unary.op == OP_INC || update->as.unary.op == OP_DEC) &&
               update->as.unary.arg && update->as.unary.arg->kind == N_NAME &&
               update->as.unary.arg->as.name.sym == sym) {
        step = update->as.unary.op == OP_INC ? 1 : -1;
    } else {
        return;
    }
    unsigned flags = 0;
    scan_fact(loop->as.forLoop.body, sym, NULL, &flags);
    if (flags & (FACT_BAD_VAR | FACT_BAD_CALL)) return;
    if (count_whole_subscripts(loop->as.forLoop.body, sym) < 1) return;
    char *slot = alloca_(f, "i64", str_fmt("is%d", f->shadowCount++));
    if (start->kind == N_NUM) {
        emit(f, "store i64 %lld, ptr %s, align 8", (long long)start->as.num.value,
             slot);
    } else {
        Val sv = emit_expr(g, f, start);
        char *sd = unbox(g, f, sv, start->t, start->line, start->col);
        char *si = tmp(f);
        emit(f, "%s = fptosi double %s to i64", si, sd);
        emit(f, "store i64 %s, ptr %s, align 8", si, slot);
    }
    f->shadows[f->nshadows].sym = sym;
    f->shadows[f->nshadows].slot = slot;
    f->shadows[f->nshadows].step = step;
    f->shadows[f->nshadows].used = 0;
    f->nshadows++;
}

static bool shadow_index(FnEmitter *f, Node *e, char **out) {
    if (!e) return false;
    Node *base = e;
    long off = 0;
    if (e->kind == N_BINARY &&
        (e->as.binary.op == OP_ADD || e->as.binary.op == OP_SUB) &&
        e->as.binary.left && e->as.binary.right &&
        e->as.binary.right->kind == N_NUM) {
        double v = e->as.binary.right->as.num.value;
        if (v != (double)(long)v) return false;
        base = e->as.binary.left;
        off = e->as.binary.op == OP_SUB ? -(long)v : (long)v;
    }
    if (!base || base->kind != N_NAME || !base->as.name.sym) return false;
    Sym *sym = base->as.name.sym;
    int iv = int_var_find(f, sym);
    if (iv >= 0) {
        char *v = tmp(f);
        emit(f, "%s = load i64, ptr %s, align 8", v, f->intvars[iv].slot);
        if (off) {
            char *w = tmp(f);
            emit(f, "%s = add i64 %s, %ld", w, v, off);
            v = w;
        }
        *out = v;
        return true;
    }
    for (int i = f->nshadows - 1; i >= 0; i--) {
        if (f->shadows[i].sym != sym) continue;
        f->shadows[i].used = 1;
        char *v = tmp(f);
        emit(f, "%s = load i64, ptr %s, align 8", v, f->shadows[i].slot);
        if (off) {
            char *w = tmp(f);
            emit(f, "%s = add i64 %s, %ld", w, v, off);
            v = w;
        }
        *out = v;
        return true;
    }
    return false;
}

static void shadow_step(IRGen *g, FnEmitter *f, Sym *sym) {
    (void)g;
    for (int i = f->nshadows - 1; i >= 0; i--) {
        if (f->shadows[i].sym != sym) continue;
        if (!f->shadows[i].used) return;
        char *v = tmp(f);
        emit(f, "%s = load i64, ptr %s, align 8", v, f->shadows[i].slot);
        char *w = tmp(f);
        emit(f, "%s = add i64 %s, %ld", w, v, f->shadows[i].step);
        emit(f, "store i64 %s, ptr %s, align 8", w, f->shadows[i].slot);
        return;
    }
}


// Whether a statement contains a loop of its own. A guard on the outer loop of
// a nest is refused for that reason: the inner loop is the one whose body runs
// the most often, so it is the one worth versioning, and versioning both would
// put four copies of the inner body in the program for one of them to run.
static bool body_has_loop(Node *n) {
    if (!n) return false;
    switch (n->kind) {
        case N_FOR:
        case N_WHILE:
        case N_DO_WHILE:
        case N_FOR_OF:
            return true;
        case N_BLOCK:
        case N_ARRAY:
            for (int i = 0; i < n->as.block.items.len; i++)
                if (body_has_loop(n->as.block.items.data[i])) return true;
            return false;
        case N_EXPR_STMT: return body_has_loop(n->as.exprStmt.expr);
        case N_DECL: return body_has_loop(n->as.decl.init);
        case N_IF: return body_has_loop(n->as.ifs.then) || body_has_loop(n->as.ifs.els);
        case N_SWITCH:
            for (int i = 0; i < n->as.switchStmt.cases.len; i++) {
                Node *clause = n->as.switchStmt.cases.data[i];
                for (int k = 0; k < clause->as.caseClause.body.len; k++)
                    if (body_has_loop(clause->as.caseClause.body.data[k])) return true;
            }
            return false;
        case N_TRY:
            return body_has_loop(n->as.tryStmt.body) ||
                   body_has_loop(n->as.tryStmt.handler) ||
                   body_has_loop(n->as.tryStmt.finalizer);
        case N_LABEL: return body_has_loop(n->as.label.stmt);
        case N_DEFER: return body_has_loop(n->as.deferStmt.body);
        default: return false;
    }
}

// ---- a loop's range guard ------------------------------------------------
//
// A subscript into a number array is tested on every element: `0 <= i` and
// `i < length`. Both are loop-invariant facts about a counted loop -- the
// counter starts at a known low value and stops at a bound, and the array's
// length is read once in the preheader -- so one test before the loop can
// stand for every one inside it. That is what the C twin of these benchmarks
// gets for free from the optimiser range-check elimination, which cannot run
// here because the counter and the bound are doubles.
//
// What is proved, for a loop `for (let i = LO; i <= HI; i++)` that never
// assigns `i`: every subscript of a body array is `arr[i + off]` for a whole
// `off` in [min, max]. If `LO + min >= 0` and `HI + max < arr.length` then every
// index reached is in range, and the body can read the array unchecked.
//
// The proof is emitted as a guard before the loop with two copies of the loop
// behind it: the fast one without the tests, the slow one exactly as it was.
// The slow copy is what makes this safe -- an array that turns out to be
// shorter runs the original code and panics on the same element, at the same
// line, as it always did.
// The condition that a double a loop counter may be compared against is a
// whole number inside the safe range. Written without a branch and without
// converting an out-of-range double: the conversion is applied to zero instead,
// which is always in range, and the comparison against NaN is false.
static char *emit_int_range_check(FnEmitter *f, char *d) {
    char *lo = tmp(f);
    emit(f, "%s = fcmp oge double %s, %s", lo, d, double_lit(-(double)INT_LOOP_SAFE));
    char *hi = tmp(f);
    emit(f, "%s = fcmp ole double %s, %s", hi, d, double_lit((double)INT_LOOP_SAFE));
    char *in = tmp(f);
    emit(f, "%s = and i1 %s, %s", in, lo, hi);
    char *safe = tmp(f);
    emit(f, "%s = select i1 %s, double %s, double %s", safe, in, d, double_lit(0.0));
    char *ti = tmp(f);
    emit(f, "%s = fptosi double %s to i64", ti, safe);
    char *back = tmp(f);
    emit(f, "%s = sitofp i64 %s to double", back, ti);
    char *whole = tmp(f);
    emit(f, "%s = fcmp oeq double %s, %s", whole, back, d);
    char *ok = tmp(f);
    emit(f, "%s = and i1 %s, %s", ok, in, whole);
    return ok;
}

static char *loop_guard(IRGen *g, FnEmitter *f, Node *st, int headers_from,
                        int strsubs_from) {
    Node *cond = st->as.forLoop.cond;
    Node *init = st->as.forLoop.init;
    if (!cond || cond->kind != N_BINARY || !init || init->kind != N_DECL ||
        !init->as.decl.sym || !init->as.decl.init)
        return NULL;
    Sym *var = init->as.decl.sym;
    BinOp op = cond->as.binary.op;
    if (op != OP_LE && op != OP_LT) return NULL;
    Node *left = cond->as.binary.left;
    Node *limit = cond->as.binary.right;
    if (!left || left->kind != N_NAME || left->as.name.sym != var || !limit) return NULL;
    // The lowest index the counter can take has to be known, or `LO + min >= 0`
    // is not something this can decide. `for (let j = i + 1; ...)` inherits it
    // from the loop `i` belongs to, which is what lets a triangle sweep -- the
    // upper half of a matrix, the pair loop in nbody -- carry a guard at all.
    Node *start = init->as.decl.init;
    long lo = 0;
    if (!whole_lo(f, start, &lo)) return NULL;
    // A counter the body can move is not a counter.
    unsigned flags = 0;
    scan_fact(st->as.forLoop.body, var, NULL, &flags);
    if (flags & (FACT_BAD_VAR | FACT_BAD_CALL)) return NULL;
    if (body_has_loop(st->as.forLoop.body)) return NULL;

    // A copy of the body costs more than the tests it removes when the body has
    // only one or two subscripts in it: nbody's pair loop reads `bodies[j]` once
    // per twelve multiplies, and versioning it measured 8% worse. Six in a
    // Levenshtein cell is what made that one win.
    int eligible = 0;
    int hits = 0;
    for (int i = headers_from; i < f->nheaders; i++) {
        long min = (long)lo + f->headers[i].minoff;
        if (!f->headers[i].shaped || min < 0) continue;
        eligible++;
        hits += f->headers[i].hits;
    }
    for (int i = strsubs_from; i < f->nstrsubs; i++)
        if (f->strsubs[i].shaped || f->strsubs[i].invariant) eligible++;
    if (!eligible || hits < 4) return NULL;

    Val lv = emit_expr(g, f, limit);
    char *limit_d = unbox(g, f, lv, limit->t, limit->line, limit->col);
    char *hi = limit_d;
    if (op == OP_LT) {
        char *below = tmp(f);
        emit(f, "%s = fsub double %s, %s", below, hi, double_lit(1));
        hi = below;
    }
    char *acc = NULL;
    for (int i = headers_from; i < f->nheaders; i++) {
        if (!f->headers[i].shaped) continue;
        if ((long)lo + f->headers[i].minoff < 0) continue;
        char *need = hi;
        if (f->headers[i].maxoff) {
            need = tmp(f);
            emit(f, "%s = fadd double %s, %s", need, hi,
                 double_lit((double)f->headers[i].maxoff));
        }
        char *ok = tmp(f);
        emit(f, "%s = fcmp olt double %s, %s", ok, need, f->headers[i].len_d);
        if (!acc) {
            acc = ok;
        } else {
            char *both = tmp(f);
            emit(f, "%s = and i1 %s, %s", both, acc, ok);
            acc = both;
        }
        if (f->nunchecked < (int)(sizeof f->unchecked / sizeof f->unchecked[0]))
            f->unchecked[f->nunchecked++] = f->headers[i].sym;
    }
    // The same proof for a string's subscript. A string is immutable, so its
    // length is the preheader's and the index is the counter plus a constant:
    // `lo + off >= 0` and `hi + off < len` prove every iteration of the loop
    // inside it, and the fast copy then reads the byte without testing a domain
    // that cannot fail. The slow copy keeps every test -- `strunchecked` is
    // popped before it is emitted.
    for (int i = strsubs_from; i < f->nstrsubs; i++) {
        if (!f->strsubs[i].shaped) continue;
        if (lo + f->strsubs[i].off < 0) continue;
        int at = -1;
        if (!str_head_lookup(f, f->strsubs[i].sym, &at)) continue;
        char *need = hi;
        if (f->strsubs[i].off) {
            need = tmp(f);
            emit(f, "%s = fadd double %s, %s", need, hi,
                 double_lit((double)f->strsubs[i].off));
        }
        char *ok = tmp(f);
        emit(f, "%s = fcmp olt double %s, %s", ok, need, f->strheads[at].len_d);
        if (!acc) {
            acc = ok;
        } else {
            char *both = tmp(f);
            emit(f, "%s = and i1 %s, %s", both, acc, ok);
            acc = both;
        }
        if (f->nstrunchecked <
            (int)(sizeof f->strunchecked / sizeof f->strunchecked[0]))
            f->strunchecked[f->nstrunchecked++] = f->strsubs[i].index;
    }
    // A string subscript that does not depend on the loop counter at all
    // (`a[i - 1]` inside a j-loop) has one domain for the whole loop, and it
    // can be tested where the loop's guard is emitted. Its index is emitted
    // once here; the fast copy then reads the byte with no test at all.
    for (int i = strsubs_from; i < f->nstrsubs; i++) {
        if (!f->strsubs[i].invariant) continue;
        int at = -1;
        if (!str_head_lookup(f, f->strsubs[i].sym, &at)) continue;
        Val iv = emit_expr(g, f, f->strsubs[i].index);
        char *idx = unbox(g, f, iv, f->strsubs[i].index->t,
                          f->strsubs[i].index->line, f->strsubs[i].index->col);
        char *non_negative = tmp(f);
        emit(f, "%s = fcmp oge double %s, %s", non_negative, idx, double_lit(0));
        char *below = tmp(f);
        emit(f, "%s = fcmp olt double %s, %s", below, idx,
             f->strheads[at].len_d);
        char *ok = tmp(f);
        emit(f, "%s = and i1 %s, %s", ok, non_negative, below);
        if (!acc) {
            acc = ok;
        } else {
            char *both = tmp(f);
            emit(f, "%s = and i1 %s, %s", both, acc, ok);
            acc = both;
        }
        if (f->nstrunchecked <
            (int)(sizeof f->strunchecked / sizeof f->strunchecked[0]))
            f->strunchecked[f->nstrunchecked++] = f->strsubs[i].index;
        if (index_is_whole(f, f->strsubs[i].index) &&
            f->npendbytes < (int)(sizeof f->pendbytes / sizeof f->pendbytes[0])) {
            int k = f->npendbytes++;
            f->pendbytes[k].index = f->strsubs[i].index;
            f->pendbytes[k].data = f->strheads[at].data;
            f->pendbytes[k].idx_double = idx;
        }
    }
    // A string's ASCII flag is as fixed as its length. Prove it here, for every
    // string this loop subscripts, so the fast copy reads bytes without asking
    // each iteration; a non-ASCII string takes the slow copy with its tests.
    for (int i = strsubs_from; i < f->nstrsubs; i++) {
        int at = -1;
        if (!str_head_lookup(f, f->strsubs[i].sym, &at)) continue;
        int seen = 0;
        for (int k = 0; k < f->nstrascii; k++)
            if (f->strascii[k] == f->strsubs[i].sym) seen = 1;
        if (seen) continue;
        char *ok = f->strheads[at].ascii;
        if (!acc) {
            acc = ok;
        } else {
            char *both = tmp(f);
            emit(f, "%s = and i1 %s, %s", both, acc, ok);
            acc = both;
        }
        if (f->nstrascii < (int)(sizeof f->strascii / sizeof f->strascii[0]))
            f->strascii[f->nstrascii++] = f->strsubs[i].sym;
    }
    // The counter and its bound become i64 in the fast copy only when both are
    // whole numbers inside the safe range: then the condition, the step and the
    // indices built from the counter are integer arithmetic, and no double
    // comparison or conversion remains in the loop's control. The slow copy
    // keeps the original double loop for a fractional or huge limit.
    if (var && start && index_is_whole(f, left)) {
        char *lck = emit_int_range_check(f, limit_d);
        Val sv = emit_expr(g, f, start);
        char *sd = unbox(g, f, sv, start->t ? start->t : T_f64, start->line,
                         start->col);
        char *sck = emit_int_range_check(f, sd);
        char *both = tmp(f);
        emit(f, "%s = and i1 %s, %s", both, lck, sck);
        if (!acc) {
            acc = both;
        } else {
            char *all = tmp(f);
            emit(f, "%s = and i1 %s, %s", all, acc, both);
            acc = all;
        }
        f->guard_int_sym = var;
    }
    return acc;
}

// Whether this loop's guard already proved the domain of this string subscript.
static bool str_index_unchecked(FnEmitter *f, Node *index) {
    for (int i = f->nstrunchecked - 1; i >= 0; i--)
        if (f->strunchecked[i] == index) return true;
    return false;
}

// Whether this loop's guard already proved this string's ASCII flag.
static bool str_ascii_proven(FnEmitter *f, Sym *sym) {
    for (int i = f->nstrascii - 1; i >= 0; i--)
        if (f->strascii[i] == sym) return true;
    return false;
}

// Whether this loop's guard already proved every subscript of `sym` in range.
static bool array_unchecked(FnEmitter *f, Sym *sym) {
    for (int i = f->nunchecked - 1; i >= 0; i--)
        if (f->unchecked[i] == sym) return true;
    return false;
}

static bool is_pure_math_call(Node *n) {
    if (!n || n->kind != N_CALL) return false;
    Node *callee = n->as.call.callee;
    if (!callee || callee->kind != N_MEMBER) return false;
    Node *obj = callee->as.member.object;
    if (!obj || obj->kind != N_NAME || !obj->as.name.value) return false;
    if (strcmp(obj->as.name.value, "Math") != 0) return false;
    const char *prop = callee->as.member.prop;
    if (!prop) return false;
    static const char *pure[] = {"sqrt", "floor", "ceil", "round", "trunc",
                                 "abs",  "pow",   "max",  "min",   "sign",
                                 "log",  "exp",   "sin",  "cos",   "tan", NULL};
    for (int i = 0; pure[i]; i++)
        if (strcmp(prop, pure[i]) == 0) return true;
    return false;
}

static void scan_fact(Node *n, Sym *var, Sym *arr, unsigned *flags);
static void scan_fact_vec(NodeVec *v, Sym *var, Sym *arr, unsigned *flags) {
    for (int i = 0; i < v->len; i++) scan_fact(v->data[i], var, arr, flags);
}

static void scan_fact(Node *n, Sym *var, Sym *arr, unsigned *flags) {
    if (!n || *flags == (FACT_BAD_VAR | FACT_BAD_ARR | FACT_BAD_CALL)) return;
    switch (n->kind) {
        case N_ASSIGN: {
            Node *t = n->as.assign.target;
            if (t && t->kind == N_NAME && t->as.name.sym == var) *flags |= FACT_BAD_VAR;
            if (t && t->kind == N_NAME && t->as.name.sym == arr) *flags |= FACT_BAD_ARR;
            if (t && t->kind == N_INDEX) {
                Node *o = t->as.index.object;
                if (o && o->kind == N_NAME && o->as.name.sym == arr)
                    *flags |= FACT_BAD_ARR;
            }
            scan_fact(t, var, arr, flags);
            scan_fact(n->as.assign.value, var, arr, flags);
            break;
        }
        case N_POSTFIX:
            if (n->as.postfix.arg && n->as.postfix.arg->kind == N_NAME &&
                n->as.postfix.arg->as.name.sym == var)
                *flags |= FACT_BAD_VAR;
            scan_fact(n->as.postfix.arg, var, arr, flags);
            break;
        case N_UNARY:
            if ((n->as.unary.op == OP_INC || n->as.unary.op == OP_DEC) &&
                n->as.unary.arg && n->as.unary.arg->kind == N_NAME &&
                n->as.unary.arg->as.name.sym == var)
                *flags |= FACT_BAD_VAR;
            scan_fact(n->as.unary.arg, var, arr, flags);
            break;
        case N_CALL:
            if (!is_pure_math_call(n)) *flags |= FACT_BAD_CALL;
            scan_fact(n->as.call.callee, var, arr, flags);
            scan_fact_vec(&n->as.call.args, var, arr, flags);
            break;
        case N_NEW:
            *flags |= FACT_BAD_CALL;
            scan_fact_vec(&n->as.newExpr.args, var, arr, flags);
            break;
        case N_AWAIT:
            *flags |= FACT_BAD_CALL;
            scan_fact(n->as.awaitExpr.arg, var, arr, flags);
            break;
        case N_YIELD:
            *flags |= FACT_BAD_CALL;
            scan_fact(n->as.yieldExpr.arg, var, arr, flags);
            break;
        case N_BLOCK:
        case N_ARRAY: scan_fact_vec(&n->as.block.items, var, arr, flags); break;
        case N_EXPR_STMT: scan_fact(n->as.exprStmt.expr, var, arr, flags); break;
        case N_DECL: scan_fact(n->as.decl.init, var, arr, flags); break;
        case N_IF:
            scan_fact(n->as.ifs.cond, var, arr, flags);
            scan_fact(n->as.ifs.then, var, arr, flags);
            scan_fact(n->as.ifs.els, var, arr, flags);
            break;
        case N_WHILE:
            scan_fact(n->as.whileLoop.cond, var, arr, flags);
            scan_fact(n->as.whileLoop.body, var, arr, flags);
            break;
        case N_DO_WHILE:
            scan_fact(n->as.doWhile.body, var, arr, flags);
            scan_fact(n->as.doWhile.cond, var, arr, flags);
            break;
        case N_FOR:
            scan_fact(n->as.forLoop.init, var, arr, flags);
            scan_fact(n->as.forLoop.cond, var, arr, flags);
            scan_fact(n->as.forLoop.update, var, arr, flags);
            scan_fact(n->as.forLoop.body, var, arr, flags);
            break;
        case N_FOR_OF:
            scan_fact(n->as.forOf.iter, var, arr, flags);
            scan_fact(n->as.forOf.body, var, arr, flags);
            break;
        case N_SWITCH:
            scan_fact(n->as.switchStmt.disc, var, arr, flags);
            for (int i = 0; i < n->as.switchStmt.cases.len; i++) {
                Node *clause = n->as.switchStmt.cases.data[i];
                scan_fact(clause->as.caseClause.test, var, arr, flags);
                for (int k = 0; k < clause->as.caseClause.body.len; k++)
                    scan_fact(clause->as.caseClause.body.data[k], var, arr, flags);
            }
            break;
        case N_RETURN: scan_fact(n->as.ret.arg, var, arr, flags); break;
        case N_THROW: scan_fact(n->as.throwStmt.arg, var, arr, flags); break;
        case N_TRY:
            scan_fact(n->as.tryStmt.body, var, arr, flags);
            scan_fact(n->as.tryStmt.handler, var, arr, flags);
            scan_fact(n->as.tryStmt.finalizer, var, arr, flags);
            break;
        case N_BINARY:
            scan_fact(n->as.binary.left, var, arr, flags);
            scan_fact(n->as.binary.right, var, arr, flags);
            break;
        case N_LOGICAL:
            scan_fact(n->as.logical.left, var, arr, flags);
            scan_fact(n->as.logical.right, var, arr, flags);
            break;
        case N_TERNARY:
            scan_fact(n->as.ternary.cond, var, arr, flags);
            scan_fact(n->as.ternary.then, var, arr, flags);
            scan_fact(n->as.ternary.els, var, arr, flags);
            break;
        case N_MEMBER: scan_fact(n->as.member.object, var, arr, flags); break;
        case N_INDEX:
            scan_fact(n->as.index.object, var, arr, flags);
            scan_fact(n->as.index.index, var, arr, flags);
            break;
        case N_SPREAD: scan_fact(n->as.spread.arg, var, arr, flags); break;
        case N_BORROW: scan_fact(n->as.borrow.expr, var, arr, flags); break;
        case N_OPT_CHAIN: scan_fact(n->as.optChain.expr, var, arr, flags); break;
        case N_AS: scan_fact(n->as.asExpr.expr, var, arr, flags); break;
        case N_TEMPLATE: scan_fact_vec(&n->as.templateLit.parts, var, arr, flags); break;
        case N_OBJECT: scan_fact_vec(&n->as.objectLit.values, var, arr, flags); break;
        case N_SUPER_CALL: scan_fact_vec(&n->as.superCall.args, var, arr, flags); break;
        case N_CHECK: scan_fact(n->as.check.expr, var, arr, flags); break;
        case N_INSTANCEOF:
            scan_fact(n->as.instanceOf.value, var, arr, flags);
            scan_fact(n->as.instanceOf.clsExpr, var, arr, flags);
            break;
        default: break;
    }
}

// `Math` is not declared or assigned anywhere in this function, so a member
// call on it is the host object's pure math and not a user object that could
// grow an array.
static bool math_is_global(Node *n) {
    if (!n) return true;
    if (n->kind == N_DECL && n->as.decl.name &&
        strcmp(n->as.decl.name, "Math") == 0)
        return false;
    switch (n->kind) {
        case N_BLOCK:
        case N_ARRAY:
            for (int i = 0; i < n->as.block.items.len; i++)
                if (!math_is_global(n->as.block.items.data[i])) return false;
            return true;
        case N_EXPR_STMT: return math_is_global(n->as.exprStmt.expr);
        case N_ASSIGN:
            if (n->as.assign.target && n->as.assign.target->kind == N_NAME &&
                n->as.assign.target->as.name.value &&
                strcmp(n->as.assign.target->as.name.value, "Math") == 0)
                return false;
            return math_is_global(n->as.assign.value);
        case N_IF:
            return math_is_global(n->as.ifs.then) && math_is_global(n->as.ifs.els);
        case N_FOR:
            return math_is_global(n->as.forLoop.init) && math_is_global(n->as.forLoop.body);
        case N_WHILE:
            return math_is_global(n->as.whileLoop.body);
        case N_DO_WHILE: return math_is_global(n->as.doWhile.body);
        case N_FOR_OF: return math_is_global(n->as.forOf.body);
        case N_TRY:
            return math_is_global(n->as.tryStmt.body) &&
                   math_is_global(n->as.tryStmt.handler) &&
                   math_is_global(n->as.tryStmt.finalizer);
        default: return true;
    }
}

// ---- a bound held in a name -----------------------------------------------
//
// `for (let i = 0; i < a.length; i++)` is not the only way to write that loop;
// people also write `const n = a.length;` above it and compare against `n`,
// which stopped the proof at the bound even though it is the same fact. The
// pass below records, on the name, which array it is the length of -- but only
// when nothing afterwards can make the two disagree.

// True when this subtree can change `bound` or `arr`: an assignment to either,
// an increment, a write through a subscript or a property, or a call that
// receives one of them. Reading either one is free. A closure defined nearby
// counts too, because it can run later and it is not tracked.
static bool writes_bound_or_array_vec(NodeVec *v, Sym *bound, Sym *arr);

static bool writes_bound_or_array(Node *n, Sym *bound, Sym *arr) {
    if (!n) return false;
    switch (n->kind) {
        case N_ASSIGN: {
            Node *t = n->as.assign.target;
            if (t && t->kind == N_NAME && (t->as.name.sym == bound || t->as.name.sym == arr))
                return true;
            if (t && (t->kind == N_INDEX || t->kind == N_MEMBER)) {
                Node *o = t->kind == N_INDEX ? t->as.index.object : t->as.member.object;
                if (o && o->kind == N_NAME && o->as.name.sym == arr) return true;
            }
            return writes_bound_or_array(t, bound, arr) ||
                   writes_bound_or_array(n->as.assign.value, bound, arr);
        }
        case N_POSTFIX:
            if (n->as.postfix.arg && n->as.postfix.arg->kind == N_NAME &&
                (n->as.postfix.arg->as.name.sym == bound ||
                 n->as.postfix.arg->as.name.sym == arr))
                return true;
            return writes_bound_or_array(n->as.postfix.arg, bound, arr);
        case N_UNARY:
            if ((n->as.unary.op == OP_INC || n->as.unary.op == OP_DEC) &&
                n->as.unary.arg && n->as.unary.arg->kind == N_NAME &&
                (n->as.unary.arg->as.name.sym == bound ||
                 n->as.unary.arg->as.name.sym == arr))
                return true;
            return writes_bound_or_array(n->as.unary.arg, bound, arr);
        case N_CALL: {
            // A method call can grow, shrink or empty the array, and a plain
            // call can be handed either one and keep it.
            Node *callee = n->as.call.callee;
            if (callee && callee->kind == N_MEMBER) {
                Node *o = callee->as.member.object;
                if (o && o->kind == N_NAME && (o->as.name.sym == arr || o->as.name.sym == bound))
                    return true;
            }
            for (int i = 0; i < n->as.call.args.len; i++) {
                Node *a = n->as.call.args.data[i];
                if (a && a->kind == N_NAME && (a->as.name.sym == arr || a->as.name.sym == bound))
                    return true;
            }
            return writes_bound_or_array(callee, bound, arr) ||
                   writes_bound_or_array_vec(&n->as.call.args, bound, arr);
        }
        case N_NEW:
            for (int i = 0; i < n->as.newExpr.args.len; i++) {
                Node *a = n->as.newExpr.args.data[i];
                if (a && a->kind == N_NAME && (a->as.name.sym == arr || a->as.name.sym == bound))
                    return true;
            }
            return writes_bound_or_array_vec(&n->as.newExpr.args, bound, arr);
        case N_BLOCK:
        case N_ARRAY: return writes_bound_or_array_vec(&n->as.block.items, bound, arr);
        case N_EXPR_STMT: return writes_bound_or_array(n->as.exprStmt.expr, bound, arr);
        case N_DECL: return writes_bound_or_array(n->as.decl.init, bound, arr);
        case N_IF:
            return writes_bound_or_array(n->as.ifs.cond, bound, arr) ||
                   writes_bound_or_array(n->as.ifs.then, bound, arr) ||
                   writes_bound_or_array(n->as.ifs.els, bound, arr);
        case N_WHILE:
            return writes_bound_or_array(n->as.whileLoop.cond, bound, arr) ||
                   writes_bound_or_array(n->as.whileLoop.body, bound, arr);
        case N_DO_WHILE:
            return writes_bound_or_array(n->as.doWhile.body, bound, arr) ||
                   writes_bound_or_array(n->as.doWhile.cond, bound, arr);
        case N_FOR:
            return writes_bound_or_array(n->as.forLoop.init, bound, arr) ||
                   writes_bound_or_array(n->as.forLoop.cond, bound, arr) ||
                   writes_bound_or_array(n->as.forLoop.update, bound, arr) ||
                   writes_bound_or_array(n->as.forLoop.body, bound, arr);
        case N_FOR_OF:
            return writes_bound_or_array(n->as.forOf.iter, bound, arr) ||
                   writes_bound_or_array(n->as.forOf.body, bound, arr);
        case N_SWITCH:
            if (writes_bound_or_array(n->as.switchStmt.disc, bound, arr)) return true;
            for (int i = 0; i < n->as.switchStmt.cases.len; i++) {
                Node *clause = n->as.switchStmt.cases.data[i];
                if (writes_bound_or_array(clause->as.caseClause.test, bound, arr)) return true;
                for (int k = 0; k < clause->as.caseClause.body.len; k++)
                    if (writes_bound_or_array(clause->as.caseClause.body.data[k], bound, arr))
                        return true;
            }
            return false;
        case N_RETURN: return writes_bound_or_array(n->as.ret.arg, bound, arr);
        case N_THROW: return writes_bound_or_array(n->as.throwStmt.arg, bound, arr);
        case N_TRY:
            return writes_bound_or_array(n->as.tryStmt.body, bound, arr) ||
                   writes_bound_or_array(n->as.tryStmt.handler, bound, arr) ||
                   writes_bound_or_array(n->as.tryStmt.finalizer, bound, arr);
        case N_DEFER: return writes_bound_or_array(n->as.deferStmt.body, bound, arr);
        case N_BINARY:
            return writes_bound_or_array(n->as.binary.left, bound, arr) ||
                   writes_bound_or_array(n->as.binary.right, bound, arr);
        case N_LOGICAL:
            return writes_bound_or_array(n->as.logical.left, bound, arr) ||
                   writes_bound_or_array(n->as.logical.right, bound, arr);
        case N_TERNARY:
            return writes_bound_or_array(n->as.ternary.cond, bound, arr) ||
                   writes_bound_or_array(n->as.ternary.then, bound, arr) ||
                   writes_bound_or_array(n->as.ternary.els, bound, arr);
        case N_MEMBER: return writes_bound_or_array(n->as.member.object, bound, arr);
        case N_INDEX:
            return writes_bound_or_array(n->as.index.object, bound, arr) ||
                   writes_bound_or_array(n->as.index.index, bound, arr);
        case N_SPREAD: return writes_bound_or_array(n->as.spread.arg, bound, arr);
        case N_BORROW: return writes_bound_or_array(n->as.borrow.expr, bound, arr);
        case N_OPT_CHAIN: return writes_bound_or_array(n->as.optChain.expr, bound, arr);
        case N_AS: return writes_bound_or_array(n->as.asExpr.expr, bound, arr);
        case N_TEMPLATE: return writes_bound_or_array_vec(&n->as.templateLit.parts, bound, arr);
        case N_OBJECT: return writes_bound_or_array_vec(&n->as.objectLit.values, bound, arr);
        case N_SUPER_CALL: return writes_bound_or_array_vec(&n->as.superCall.args, bound, arr);
        case N_AWAIT: return writes_bound_or_array(n->as.awaitExpr.arg, bound, arr);
        case N_YIELD: return writes_bound_or_array(n->as.yieldExpr.arg, bound, arr);
        case N_CHECK: return writes_bound_or_array(n->as.check.expr, bound, arr);
        case N_INSTANCEOF:
            return writes_bound_or_array(n->as.instanceOf.value, bound, arr) ||
                   writes_bound_or_array(n->as.instanceOf.clsExpr, bound, arr);
        // A nested function can be called later and change either one.
        case N_FN: return true;
        case N_FN_DECL: return true;
        case N_CLASS_DECL: return true;
        default: return false;
    }
}

static bool writes_bound_or_array_vec(NodeVec *v, Sym *bound, Sym *arr) {
    for (int i = 0; i < v->len; i++)
        if (writes_bound_or_array(v->data[i], bound, arr)) return true;
    return false;
}

// Records `const n = a.length` on `n`, for every body in the program. A body
// whose array or name is written anywhere after that line keeps no proof, and
// then the loop that compares against the name is emitted with its checks.
static void mark_length_bounds(Node *body);

static void mark_length_bounds_fn_body(FnNode *fn) {
    if (fn && fn->body) mark_length_bounds(fn->body);
}

static void mark_length_bounds_walk(Node *n) {
    if (!n) return;
    switch (n->kind) {
        case N_FN: mark_length_bounds_fn_body(n->as.fnExpr.fn); return;
        case N_FN_DECL: mark_length_bounds_fn_body(n->as.fnDecl.fn); return;
        case N_CLASS_DECL: {
            ClassDecl *cls = n->as.classDecl.cls;
            for (int i = 0; i < cls->methods.len; i++) mark_length_bounds_fn_body(cls->methods.data[i]);
            mark_length_bounds_fn_body(cls->ctor);
            return;
        }
        default: break;
    }
    // The forms a statement can take, walked for nested functions only.
    switch (n->kind) {
        case N_BLOCK:
        case N_ARRAY:
            for (int i = 0; i < n->as.block.items.len; i++)
                mark_length_bounds_walk(n->as.block.items.data[i]);
            break;
        case N_EXPR_STMT: mark_length_bounds_walk(n->as.exprStmt.expr); break;
        case N_DECL: mark_length_bounds_walk(n->as.decl.init); break;
        case N_ASSIGN: mark_length_bounds_walk(n->as.assign.value); break;
        case N_IF:
            mark_length_bounds_walk(n->as.ifs.then);
            mark_length_bounds_walk(n->as.ifs.els);
            break;
        case N_WHILE: mark_length_bounds_walk(n->as.whileLoop.body); break;
        case N_DO_WHILE: mark_length_bounds_walk(n->as.doWhile.body); break;
        case N_FOR:
            mark_length_bounds_walk(n->as.forLoop.init);
            mark_length_bounds_walk(n->as.forLoop.body);
            break;
        case N_FOR_OF: mark_length_bounds_walk(n->as.forOf.body); break;
        case N_SWITCH:
            for (int i = 0; i < n->as.switchStmt.cases.len; i++) {
                Node *clause = n->as.switchStmt.cases.data[i];
                for (int k = 0; k < clause->as.caseClause.body.len; k++)
                    mark_length_bounds_walk(clause->as.caseClause.body.data[k]);
            }
            break;
        case N_TRY:
            mark_length_bounds_walk(n->as.tryStmt.body);
            mark_length_bounds_walk(n->as.tryStmt.handler);
            mark_length_bounds_walk(n->as.tryStmt.finalizer);
            break;
        case N_DEFER: mark_length_bounds_walk(n->as.deferStmt.body); break;
        default: break;
    }
}

static void mark_length_bounds_items(NodeVec *items) {
    for (int i = 0; i < items->len; i++) {
        Node *item = items->data[i];
        if (item->kind != N_DECL || !item->as.decl.sym || !item->as.decl.init) continue;
        Node *init = item->as.decl.init;
        if (init->kind != N_MEMBER || init->as.member.lengthOf != 2) continue;
        Node *obj = init->as.member.object;
        if (!obj || obj->kind != N_NAME || !obj->as.name.sym) continue;
        Sym *arr = obj->as.name.sym;
        if (arr == item->as.decl.sym) continue;
        if (writes_bound_or_array_vec(items, item->as.decl.sym, arr)) continue;
        item->as.decl.sym->lenOfArray = arr;
    }
}

// A function body is a block; a module body is the block's statement list, so
// the two entry points differ only in where the statements come from.
static void mark_length_bounds(Node *body) {
    if (!body) return;
    if (body->kind == N_BLOCK || body->kind == N_ARRAY) mark_length_bounds_items(&body->as.block.items);
    mark_length_bounds_walk(body);
}

static void mark_length_bounds_vec(NodeVec *v) {
    mark_length_bounds_items(v);
    for (int i = 0; i < v->len; i++) mark_length_bounds_walk(v->data[i]);
}

static void mark_program_length_bounds(Analyzed *a) {
    for (int i = 0; i < a->syms.len; i++) a->syms.data[i]->lenOfArray = NULL;
    Program *prog = a->prog;
    for (int i = 0; i < prog->modules.len; i++) {
        Module *m = prog->modules.data[i];
        mark_length_bounds_vec(&m->body);
    }
}

// The loop variable `var` satisfies lo <= var < arr.length at the top of the
// body, and no access to arr in the body can invalidate that.
static void index_fact_push(IRGen *g, FnEmitter *f, Node *loop) {
    if (f->nfacts == (int)(sizeof f->facts / sizeof f->facts[0])) return;
    Node *init = loop->as.forLoop.init;
    Node *cond = loop->as.forLoop.cond;
    Node *update = loop->as.forLoop.update;
    if (!init || init->kind != N_DECL || !init->as.decl.sym) return;
    Node *start = init->as.decl.init;
    if (!start) return;
    if (!update || update->kind != N_POSTFIX || update->as.postfix.op != OP_INC)
        return;
    if (!update->as.postfix.arg || update->as.postfix.arg->kind != N_NAME ||
        update->as.postfix.arg->as.name.sym != init->as.decl.sym)
        return;
    if (!cond || cond->kind != N_BINARY || cond->as.binary.op != OP_LT) return;
    Node *left = cond->as.binary.left;
    Node *right = cond->as.binary.right;
    if (!left || left->kind != N_NAME || left->as.name.sym != init->as.decl.sym)
        return;
    Sym *arr_sym = NULL;
    if (right && right->kind == N_MEMBER && right->as.member.lengthOf == 2) {
        Node *obj = right->as.member.object;
        if (obj && obj->kind == N_NAME) arr_sym = obj->as.name.sym;
    } else if (right && right->kind == N_NAME && right->as.name.sym &&
               right->as.name.sym->lenOfArray) {
        // `const n = a.length` above the loop: the same bound, proven earlier.
        arr_sym = right->as.name.sym->lenOfArray;
    }
    if (!arr_sym) return;
    long lo = 0;
    if (start->kind == N_NUM) {
        double v = start->as.num.value;
        if (!(v >= 0) || v != (double)(long)v) return;
        lo = (long)v;
    } else if (start->kind == N_BINARY && (start->as.binary.op == OP_ADD ||
                                           start->as.binary.op == OP_SUB)) {
        // `for (let j = i + 1; j < a.length; j++)` -- the upper triangle of a
        // matrix, the pair sweep in nbody, every loop that starts where the
        // enclosing one left off. `i + k` is not a literal, so this used to stop
        // at the bound and the body's `a[j]` paid the whole range test on every
        // access. The enclosing loop is the one that makes it provable: if `i`
        // satisfies lo <= i < a.length and cannot move inside that body (which
        // is what puts its fact on the stack, and this loop is inside it), then
        // `j = i + k` starts k slots further along and is in range too. Both are
        // doubles holding whole numbers here, and a whole number below 2^31 plus
        // a whole k is exact in a double, so the arithmetic between them cannot
        // move `j` off the integers the bound talks about.
        Node *src = start->as.binary.left;
        Node *off_node = start->as.binary.right;
        if (!src || src->kind != N_NAME || !src->as.name.sym) return;
        if (!off_node || off_node->kind != N_NUM) return;
        double k = off_node->as.num.value;
        if (k != (double)(long)k) return;
        long off = start->as.binary.op == OP_ADD ? (long)k : -(long)k;
        bool inherited = false;
        for (int i = f->nfacts - 1; i >= 0; i--) {
            if (f->facts[i].var != src->as.name.sym) continue;
            if (f->facts[i].arr != arr_sym) break;
            lo = f->facts[i].lo + off;
            inherited = true;
            break;
        }
        if (!inherited || lo < 0) return;
    } else {
        return;
    }
    if (!math_is_global(f->fn ? f->fn->body : NULL)) return;
    unsigned flags = 0;
    scan_fact(loop->as.forLoop.body, init->as.decl.sym, arr_sym, &flags);
    if (flags) return;
    f->facts[f->nfacts].var = init->as.decl.sym;
    f->facts[f->nfacts].arr = arr_sym;
    f->facts[f->nfacts].lo = lo;
    f->nfacts++;
}

// The constant offset of `index` from a loop variable, or false when the
// expression is not `var`, `var + k` or `var - k` with a whole k.
static bool index_offset(Node *index, Sym *var, long *off) {
    if (!index) return false;
    if (index->kind == N_NAME && index->as.name.sym == var) {
        *off = 0;
        return true;
    }
    if (index->kind != N_BINARY) return false;
    Node *a = index->as.binary.left;
    Node *b = index->as.binary.right;
    if (!a || !b) return false;
    bool minus = index->as.binary.op == OP_SUB;
    if (index->as.binary.op != OP_ADD && !minus) return false;
    if (!(a->kind == N_NAME && a->as.name.sym == var) || b->kind != N_NUM)
        return false;
    double v = b->as.num.value;
    if (v != (double)(long)v) return false;
    *off = minus ? -(long)v : (long)v;
    return true;
}

// True when this `arr[index]` needs no check: an enclosing loop proved it in
// range, and at least a whole number of slots above zero.
static bool index_is_proven(FnEmitter *f, Node *e) {
    Node *obj = e->as.index.object;
    Node *index = e->as.index.index;
    if (!obj || obj->kind != N_NAME || !obj->as.name.sym) return false;
    for (int i = f->nfacts - 1; i >= 0; i--) {
        if (f->facts[i].arr != obj->as.name.sym) continue;
        long off = 0;
        if (!index_offset(index, f->facts[i].var, &off)) continue;
        if (off > 0) continue;                      // above the bound
        if (f->facts[i].lo + off < 0) continue;      // could be negative
        return true;
    }
    return false;
}

static Val emit_array_read(IRGen *g, FnEmitter *f, const char *boxed, Node *e) {
    char *arr = as_ptr(f, boxed);
    // An enclosing loop already proved this index inside the array, so the
    // header's length is not needed and neither test is emitted.
    char *len = NULL, *len_d = NULL, *data = NULL;
    bool hoisted = hoisted_header(f, e, &len, &len_d, &data);
    if (index_is_proven(f, e) || index_is_guarded(f, e)) {
        if (!hoisted) {
            char *data_slot = tmp(f);
            emit(f, "%s = getelementptr i8, ptr %s, i64 %d", data_slot, arr,
                 OFF_ARR_DATA);
            data = tmp(f);
            emit(f, "%s = load ptr, ptr %s, align 8", data, data_slot);
        }
        char *i = NULL;
        if (!shadow_index(f, e->as.index.index, &i)) {
            Val index_val = emit_expr(g, f, e->as.index.index);
            char *index =
                unbox(g, f, index_val, e->as.index.index->t, e->line, e->col);
            i = tmp(f);
            emit(f, "%s = fptosi double %s to i64", i, index);
        }
        char *slot = tmp(f);
        emit(f, "%s = getelementptr i64, ptr %s, i64 %s", slot, data, i);
        char *value = tmp(f);
        emit(f, "%s = load i64, ptr %s, align 8", value, slot);
        Val out = {value, REP_I64};
        return out;
    }
    if (!hoisted) {
        char *len_slot = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", len_slot, arr, OFF_ARR_LEN);
        len = tmp(f);
        emit(f, "%s = load i32, ptr %s, align 4", len, len_slot);
        len_d = tmp(f);
        emit(f, "%s = uitofp i32 %s to double", len_d, len);
        char *data_slot = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", data_slot, arr, OFF_ARR_DATA);
        data = tmp(f);
        emit(f, "%s = load ptr, ptr %s, align 8", data, data_slot);
    }

    Val index_val = emit_expr(g, f, e->as.index.index);
    char *index = unbox(g, f, index_val, e->as.index.index->t, e->line, e->col);
    // The domain test is on the doubles: `0 <= index < length` needs no integer
    // conversion and is false for NaN and infinity. Only a value that passes it
    // is converted, because fptosi of a double outside the integer range is
    // poison; the second test rejects fractional indices, which would
    // otherwise read a neighbouring slot.
    char *non_negative = tmp(f);
    emit(f, "%s = fcmp oge double %s, %s", non_negative, index, double_lit(0));
    char *below = tmp(f);
    emit(f, "%s = fcmp olt double %s, %s", below, index, len_d);
    char *in_domain = tmp(f);
    emit(f, "%s = and i1 %s, %s", in_domain, non_negative, below);
    char *i = tmp(f);
    char *as_double = tmp(f);
    char *exact = tmp(f);

    char *whole = label(f, "inbounds");
    char *inside = label(f, "inboundsload");
    char *outside = label(f, "outofbounds");
    char *cont = label(f, "inboundscont");
    if (index_is_whole(f, e->as.index.index)) {
        // A whole index is exact, so the conversion cannot round and there is
        // nothing for the second test to catch.
        cond_br(f, in_domain, whole, outside);
        label_line(f, whole);
        if (!shadow_index(f, e->as.index.index, &i))
            emit(f, "%s = fptosi double %s to i64", i, index);
        br(f, inside);
    } else {
        cond_br(f, in_domain, whole, outside);
        label_line(f, whole);
        emit(f, "%s = fptosi double %s to i64", i, index);
        emit(f, "%s = sitofp i64 %s to double", as_double, i);
        emit(f, "%s = fcmp oeq double %s, %s", exact, index, as_double);
        cond_br(f, exact, inside, outside);
    }
    label_line(f, inside);
    char *slot = tmp(f);
    emit(f, "%s = getelementptr i64, ptr %s, i64 %s", slot, data, i);
    char *value = tmp(f);
    emit(f, "%s = load i64, ptr %s, align 8", value, slot);
    br(f, cont);
    // An index outside 0..length-1 is a range panic at this expression, so the
    // out-of-range edge never yields a value: no `undefined` can reach a slot
    // the checker calls `number`. A destructuring slot is not this read -- it
    // steps the pattern's iterator, which answers undefined instead.
    label_line(f, outside);
    declare(g, "tandem_array_index_panic", "void (double, double, i32, i32)");
    emit(f, "call void @tandem_array_index_panic(double %s, double %s, i32 %d, i32 %d)",
         index, len_d, e->line, e->col);
    emit(f, "unreachable");
    label_line(f, cont);
    char *phi = tmp(f);
    emit(f, "%s = phi i64 [ %s, %%%s ]", phi, value, inside);
    Val out = {phi, REP_I64};
    return out;
}

// `a[i] = v` where `a` is a known array: the same domain guard the read uses,
// with the general entry point kept as the slow path for a negative index, a
// fractional index, an index past the end (which panics, as #39 made it) or a
// receiver whose static type lies. A store used to go through the general
// index-assign entry point on every iteration, which is the other half of a
// table-filling loop's cost.
//
// The domain test runs on the doubles and the conversion comes after it. That
// order is not a detail: fptosi of a double outside the integer range is poison,
// so an edit that converts first turns `a[1e300] = v` into a latent wrong-memory
// write instead of a range panic. `0 <= index < length` needs no conversion, is
// false for NaN and infinity, and only a value that passed it is converted.
static void emit_array_store(IRGen *g, FnEmitter *f, Node *target, const char *boxed,
                             Val index_val, Val value, Ty *idx_ty, int line,
                             int col) {
    char *index = unbox(g, f, index_val, idx_ty, line, col);

    char *arr = as_ptr(f, boxed);
    char *len = NULL, *len_d = NULL, *data = NULL;
    bool hoisted = hoisted_header(f, target, &len, &len_d, &data);
    if (index_is_guarded(f, target)) {
        char *ii = NULL;
        if (!shadow_index(f, target->as.index.index, &ii)) {
            Val index_val_ = index_val;
            char *ix = unbox(g, f, index_val_, idx_ty, line, col);
            ii = tmp(f);
            emit(f, "%s = fptosi double %s to i64", ii, ix);
        }
        if (!hoisted) {
            char *ds = tmp(f);
            emit(f, "%s = getelementptr i8, ptr %s, i64 %d", ds, arr, OFF_ARR_DATA);
            data = tmp(f);
            emit(f, "%s = load ptr, ptr %s, align 8", data, ds);
        }
        char *slot = tmp(f);
        emit(f, "%s = getelementptr i64, ptr %s, i64 %s", slot, data, ii);
        emit(f, "store i64 %s, ptr %s, align 8", box(f, value), slot);
        return;
    }
    if (!hoisted) {
        char *len_slot = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", len_slot, arr, OFF_ARR_LEN);
        len = tmp(f);
        emit(f, "%s = load i32, ptr %s, align 4", len, len_slot);
        len_d = tmp(f);
        emit(f, "%s = uitofp i32 %s to double", len_d, len);
    }
    char *non_negative = tmp(f);
    emit(f, "%s = fcmp oge double %s, %s", non_negative, index, double_lit(0));
    char *below = tmp(f);
    emit(f, "%s = fcmp olt double %s, %s", below, index, len_d);
    char *in_domain = tmp(f);
    emit(f, "%s = and i1 %s, %s", in_domain, non_negative, below);

    char *whole = label(f, "storewhole");
    char *inside = label(f, "storeinbounds");
    char *slow = label(f, "storeslow");
    char *done = label(f, "storedone");
    cond_br(f, in_domain, whole, slow);

    label_line(f, whole);
    char *i = NULL;
    if (!shadow_index(f, target->as.index.index, &i)) {
        i = tmp(f);
        emit(f, "%s = fptosi double %s to i64", i, index);
    }
    if (index_is_whole(f, target->as.index.index)) {
        br(f, inside);
    } else {
        char *as_double = tmp(f);
        emit(f, "%s = sitofp i64 %s to double", as_double, i);
        char *exact = tmp(f);
        emit(f, "%s = fcmp oeq double %s, %s", exact, index, as_double);
        cond_br(f, exact, inside, slow);
    }

    label_line(f, inside);
    if (!hoisted) {
        char *data_slot = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", data_slot, arr,
             OFF_ARR_DATA);
        data = tmp(f);
        emit(f, "%s = load ptr, ptr %s, align 8", data, data_slot);
    }
    char *slot = tmp(f);
    emit(f, "%s = getelementptr i64, ptr %s, i64 %s", slot, data, i);
    emit(f, "store i64 %s, ptr %s, align 8", box(f, value), slot);
    br(f, done);

    label_line(f, slow);
    declare(g, "tandem_index_set", "void (i64, i64, i64, i32, i32)");
    emit(f, "call void @tandem_index_set(i64 %s, i64 %s, i64 %s, i32 %d, i32 %d)",
         boxed, box(f, index_val), box(f, value), line, col);
    br(f, done);
    label_line(f, done);
}

// A nested subscript `base[row][col]` whose base is an array of arrays and
// whose two indices are numbers. The emitter fuses the two subscripts into one
// chain: check the row, load the row's data pointer, check the column and load
// the cell, instead of materialising the row through a full indexed read and
// then indexing the value again. The row is still an ordinary array value, so
// its header and bounds check are unchanged; only the temporary value and its
// extra block/phi are gone.
static bool nested_index_shape(Node *e, Node **base, Node **row, Node **col) {
    if (!e || e->kind != N_INDEX || e->as.index.optional) return false;
    Node *inner = e->as.index.object;
    if (!inner || inner->kind != N_INDEX || inner->as.index.optional) return false;
    Node *b = inner->as.index.object;
    if (!b || !b->t || b->t->k != TY_ARRAY || !b->t->elem ||
        b->t->elem->k != TY_ARRAY)
        return false;
    if (!inner->t || inner->t->k != TY_ARRAY) return false;
    Node *ri = inner->as.index.index;
    Node *ci = e->as.index.index;
    if (!ri || !ri->t || ri->t->k != TY_NUMBER) return false;
    if (!ci || !ci->t || ci->t->k != TY_NUMBER) return false;
    *base = b;
    *row = ri;
    *col = ci;
    return true;
}

// One array subscript as an integer, with the domain guard the single-level
// read and store paths use. `unchecked` skips the guard where an enclosing loop
// already proved the access in range; a whole loop counter skips the exactness
// test because its value cannot be fractional. The panic is on the doubles so
// that converting an out-of-range value is never reached: fptosi of a double
// outside the integer range is poison.
static char *emit_index_i64(IRGen *g, FnEmitter *f, Node *index, char *len_d,
                            int line, int col, bool unchecked) {
    if (unchecked) {
        char *i = NULL;
        if (shadow_index(f, index, &i)) return i;
        Val iv = emit_expr(g, f, index);
        char *d = unbox(g, f, iv, index->t, line, col);
        i = tmp(f);
        emit(f, "%s = fptosi double %s to i64", i, d);
        return i;
    }
    Val iv = emit_expr(g, f, index);
    char *d = unbox(g, f, iv, index->t, line, col);
    char *non_negative = tmp(f);
    emit(f, "%s = fcmp oge double %s, %s", non_negative, d, double_lit(0));
    char *below = tmp(f);
    emit(f, "%s = fcmp olt double %s, %s", below, d, len_d);
    char *in_domain = tmp(f);
    emit(f, "%s = and i1 %s, %s", in_domain, non_negative, below);

    char *inside = label(f, "nestedin");
    char *outside = label(f, "nestedout");
    char *done = label(f, "nesteddone");
    cond_br(f, in_domain, inside, outside);
    label_line(f, inside);
    char *i = NULL;
    if (index_is_whole(f, index)) {
        if (!shadow_index(f, index, &i)) {
            i = tmp(f);
            emit(f, "%s = fptosi double %s to i64", i, d);
        }
        br(f, done);
    } else {
        i = tmp(f);
        emit(f, "%s = fptosi double %s to i64", i, d);
        char *as_double = tmp(f);
        emit(f, "%s = sitofp i64 %s to double", as_double, i);
        char *exact = tmp(f);
        emit(f, "%s = fcmp oeq double %s, %s", exact, d, as_double);
        cond_br(f, exact, done, outside);
    }
    label_line(f, outside);
    declare(g, "tandem_array_index_panic", "void (double, double, i32, i32)");
    emit(f, "call void @tandem_array_index_panic(double %s, double %s, i32 %d, i32 %d)",
         d, len_d, line, col);
    emit(f, "unreachable");
    label_line(f, done);
    char *out = tmp(f);
    emit(f, "%s = phi i64 [ %s, %%%s ]", out, i, inside);
    return out;
}

static Val emit_nested_array_read(IRGen *g, FnEmitter *f, Node *e) {
    Node *inner = e->as.index.object;
    Node *base_node = inner->as.index.object;
    Val base_val = emit_expr(g, f, base_node);
    char *base = as_ptr(f, box(f, base_val));
    char *len = NULL, *len_d = NULL, *data = NULL;
    bool hoisted = hoisted_header(f, inner, &len, &len_d, &data);
    bool unchecked = index_is_proven(f, inner) || index_is_guarded(f, inner);
    if (!hoisted) {
        char *len_slot = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", len_slot, base, OFF_ARR_LEN);
        len = tmp(f);
        emit(f, "%s = load i32, ptr %s, align 4", len, len_slot);
        len_d = tmp(f);
        emit(f, "%s = uitofp i32 %s to double", len_d, len);
        char *data_slot = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", data_slot, base,
             OFF_ARR_DATA);
        data = tmp(f);
        emit(f, "%s = load ptr, ptr %s, align 8", data, data_slot);
    }
    char *ri = emit_index_i64(g, f, inner->as.index.index, len_d, inner->line,
                              inner->col, unchecked);
    char *row_slot = tmp(f);
    emit(f, "%s = getelementptr i64, ptr %s, i64 %s", row_slot, data, ri);
    char *row_bits = tmp(f);
    emit(f, "%s = load i64, ptr %s, align 8", row_bits, row_slot);
    char *row = as_ptr(f, row_bits);
    char *rlen_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", rlen_slot, row, OFF_ARR_LEN);
    char *rlen = tmp(f);
    emit(f, "%s = load i32, ptr %s, align 4", rlen, rlen_slot);
    char *rlen_d = tmp(f);
    emit(f, "%s = uitofp i32 %s to double", rlen_d, rlen);
    char *rdata_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", rdata_slot, row, OFF_ARR_DATA);
    char *rdata = tmp(f);
    emit(f, "%s = load ptr, ptr %s, align 8", rdata, rdata_slot);
    char *ci = emit_index_i64(g, f, e->as.index.index, rlen_d, e->line, e->col,
                              false);
    char *slot = tmp(f);
    emit(f, "%s = getelementptr i64, ptr %s, i64 %s", slot, rdata, ci);
    char *value = tmp(f);
    emit(f, "%s = load i64, ptr %s, align 8", value, slot);
    Val out = {value, REP_I64};
    return out;
}

static void emit_nested_array_store(IRGen *g, FnEmitter *f, Node *target,
                                    Val value, int line, int col) {
    Node *inner = target->as.index.object;
    Node *base_node = inner->as.index.object;
    Val base_val = emit_expr(g, f, base_node);
    char *base = as_ptr(f, box(f, base_val));
    char *len = NULL, *len_d = NULL, *data = NULL;
    bool hoisted = hoisted_header(f, inner, &len, &len_d, &data);
    bool unchecked = index_is_proven(f, inner) || index_is_guarded(f, inner);
    if (!hoisted) {
        char *len_slot = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", len_slot, base, OFF_ARR_LEN);
        len = tmp(f);
        emit(f, "%s = load i32, ptr %s, align 4", len, len_slot);
        len_d = tmp(f);
        emit(f, "%s = uitofp i32 %s to double", len_d, len);
        char *data_slot = tmp(f);
        emit(f, "%s = getelementptr i8, ptr %s, i64 %d", data_slot, base,
             OFF_ARR_DATA);
        data = tmp(f);
        emit(f, "%s = load ptr, ptr %s, align 8", data, data_slot);
    }
    char *ri = emit_index_i64(g, f, inner->as.index.index, len_d, inner->line,
                              inner->col, unchecked);
    char *row_slot = tmp(f);
    emit(f, "%s = getelementptr i64, ptr %s, i64 %s", row_slot, data, ri);
    char *row_bits = tmp(f);
    emit(f, "%s = load i64, ptr %s, align 8", row_bits, row_slot);
    char *row = as_ptr(f, row_bits);
    char *rlen_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", rlen_slot, row, OFF_ARR_LEN);
    char *rlen = tmp(f);
    emit(f, "%s = load i32, ptr %s, align 4", rlen, rlen_slot);
    char *rlen_d = tmp(f);
    emit(f, "%s = uitofp i32 %s to double", rlen_d, rlen);
    char *rdata_slot = tmp(f);
    emit(f, "%s = getelementptr i8, ptr %s, i64 %d", rdata_slot, row, OFF_ARR_DATA);
    char *rdata = tmp(f);
    emit(f, "%s = load ptr, ptr %s, align 8", rdata, rdata_slot);
    char *ci = emit_index_i64(g, f, target->as.index.index, rlen_d, line, col,
                              false);
    char *slot = tmp(f);
    emit(f, "%s = getelementptr i64, ptr %s, i64 %s", slot, rdata, ci);
    emit(f, "store i64 %s, ptr %s, align 8", box(f, value), slot);
}

// Whether `e` is `s[i]` on a string, the shape whose result is a one-character
// string only for the caller to throw it away in a comparison.
static bool is_string_index(Node *e) {
    return e->kind == N_INDEX && !e->as.index.optional && e->as.index.object->t &&
           e->as.index.object->t->k == TY_STRING && e->as.index.index->t &&
           e->as.index.index->t->k == TY_NUMBER;
}

// `Math.PI` and its siblings are constants, so a read of one is a double
// literal rather than a call into the runtime with a strcmp inside it. The
// fold is only valid while `Math` is the host object, which is the same check
// the bounds-elision analysis uses.
static bool math_constant_value(const char *name, double *out) {
    struct { const char *name; double v; } table[] = {
        {"PI", 3.14159265358979323846},      {"E", 2.71828182845904523536},
        {"LN2", 0.69314718055994530942},     {"LN10", 2.30258509299404568402},
        {"LOG2E", 1.44269504088896340736},   {"LOG10E", 0.43429448190325182765},
        {"SQRT2", 1.41421356237309504880},   {"SQRT1_2", 0.70710678118654752440},
    };
    if (!name) return false;
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++) {
        if (strcmp(name, table[i].name) == 0) {
            *out = table[i].v;
            return true;
        }
    }
    return false;
}

// The code-point count of a literal's bytes, by the rule the runtime walks by:
// a valid sequence is one code point, and a byte that does not start one -- a
// stray continuation byte, an over-long lead, a truncated sequence -- is a code
// point of its own. Two places need this number and they disagreed once: the
// literal's header and the constant folded into `.length` counted continuation
// bytes away instead of decoding, so `"é\x80é".length` answered 2 while the
// string itself answers 3 and the loop over it stopped a character early.
static uint32_t str_const_cp_len(const char *text, size_t len) {
    uint32_t cplen = 0;
    for (size_t i = 0; i < len;) {
        unsigned char c = (unsigned char)text[i];
        size_t n = 1;
        if (c >= 0xC2 && c <= 0xDF) n = 2;
        else if (c >= 0xE0 && c <= 0xEF) n = 3;
        else if (c >= 0xF0 && c <= 0xF4) n = 4;
        if (i + n > len) n = 1;
        bool ok = true;
        for (size_t k = 1; k < n; k++) {
            if (((unsigned char)text[i + k] & 0xC0) != 0x80) ok = false;
        }
        i += ok ? n : 1;
        cplen++;
    }
    return cplen;
}

static Val emit_member(IRGen *g, FnEmitter *f, Node *e) {
    if (e->as.member.memberKind == MK_HOST_PROP) {
        Node *obj = e->as.member.object;
        double c;
        if (obj && obj->kind == N_NAME && obj->as.name.value &&
            strcmp(obj->as.name.value, "Math") == 0 &&
            math_constant_value(e->as.member.prop, &c) &&
            math_is_global(f->fn ? f->fn->body : NULL)) {
            Val v = {double_lit(c), REP_DOUBLE};
            return v;
        }
    }
    // A code-point count reads the string's header and is handed nothing it
    // could store, so the read that feeds it does not have to clear the owned
    // flag. That is what keeps `s = s + x` appending in place inside a loop that
    // also asks for `s.length`: a freeze there makes every append grow and copy
    // the whole prefix, which is quadratic and was measured at 62x.
    // A literal's code-point count is known here, and constant propagation puts
    // one under the member whenever a module-scope `const` string is folded:
    // `for (let i = 0; i < s.length; i++)` on such a binding was paying a
    // `tandem_str_cp_length_at` call per iteration for a number no input can
    // change -- measured at 41 instructions per character.
    if (e->as.member.memberKind == MK_LENGTH && e->as.member.lengthOf == 1 &&
        e->as.member.object && e->as.member.object->kind == N_STR) {
        const char *lit = e->as.member.object->as.str.value;
        size_t n = e->as.member.object->as.str.len;
        double cps = (double)str_const_cp_len(lit, n);
        Val v = {double_lit(cps), REP_DOUBLE};
        return v;
    }
    bool borrowed_len = e->as.member.memberKind == MK_LENGTH &&
                        e->as.member.lengthOf == 1 && e->as.member.object &&
                        e->as.member.object->kind == N_NAME &&
                        e->as.member.object->as.name.sym &&
                        e->as.member.object->as.name.sym->strAppend;
    Val obj_val = borrowed_len
                      ? read_sym_maybe(g, f, e->as.member.object->as.name.sym, false)
                      : emit_expr(g, f, e->as.member.object);
    char *obj = box(f, obj_val);
    if (e->as.member.optional) emit_chain_check(f, obj);
    switch (e->as.member.memberKind) {
        case MK_LENGTH: {
            if (e->as.member.lengthOf == 1 && e->as.member.object &&
                e->as.member.object->kind == N_NAME) {
                Sym *hoisted = e->as.member.object->as.name.sym;
                for (int i = f->nstrlens - 1; i >= 0; i--) {
                    if (f->strlens[i].sym != hoisted) continue;
                    Val v = {f->strlens[i].len_d, REP_DOUBLE};
                    return v;
                }
            }
            if (e->as.member.lengthOf == 1) {
                // Strings count code points, not bytes. The value may be a
                // subscript past the end, which is `undefined` with a `string`
                // static type, so the call carries the span and raises there.
                declare(g, "tandem_str_cp_length_at", "double (i64, i32, i32)");
                char *out = tmp(f);
                emit(f, "%s = call double @tandem_str_cp_length_at(i64 %s, i32 %d, i32 %d)",
                     out, obj, e->line, e->col);
                Val v = {out, REP_DOUBLE};
                return v;
            }
            char *ptr = tmp(f);
            emit(f, "%s = inttoptr i64 %s to ptr", ptr, ptr_of(f, obj));
            char *slot = tmp(f);
            emit(f, "%s = getelementptr i8, ptr %s, i64 %d", slot, ptr, OFF_STR_LEN);
            char *len = tmp(f);
            emit(f, "%s = load i32, ptr %s, align 4", len, slot);
            char *out = tmp(f);
            emit(f, "%s = uitofp i32 %s to double", out, len);
            Val v = {out, REP_DOUBLE};
            return v;
        }
        case MK_FIELD: {
            char *ptr = tmp(f);
            emit(f, "%s = inttoptr i64 %s to ptr", ptr, ptr_of(f, obj));
            char *slot = tmp(f);
            emit(f, "%s = getelementptr i8, ptr %s, i64 %d", slot, ptr,
                 OFF_INST_FIELDS + 8 * e->as.member.fieldIndex);
            char *v = tmp(f);
            // A field's slot index is its offset, so two different field
            // indices never share bytes in one instance. Saying that to the
            // optimiser lets it keep the fields in registers and pack the
            // independent x/y ones into SSE pairs: measured at -56M on nbody.
            emit(f, "%s = load i64, ptr %s, align 8, !tbaa !%d", v, slot,
                 1000 + 2 * (e->as.member.fieldIndex % TBAA_FIELDS));
            Val out = {v, REP_I64};
            return out;
        }
        case MK_STATIC_FIELD: {
            // The slot belongs to the class that declares the field, which is
            // not necessarily the class it was read through. Inside the class
            // itself `this` already is the class object; elsewhere the class
            // symbol is read (a global cell at module level, a captured cell
            // inside a function).
            char *owner_val =
                e->as.member.object->kind == N_THIS
                    ? obj
                    : box(f, read_sym(g, f, e->as.member.owner->sym));
            declare(g, "tandem_class_static_get", "i64 (i64, i32)");
            char *v = tmp(f);
            emit(f, "%s = call i64 @tandem_class_static_get(i64 %s, i32 %d)", v,
                 owner_val, e->as.member.fieldIndex);
            Val out = {v, REP_I64};
            return out;
        }
        case MK_GETTER: {
            Node *recv_node = e->as.member.object;
            bool through_super =
                recv_node->kind == N_THIS && recv_node->as.thisExpr.isSuper;
            if (e->as.member.fn->overridden && !through_super) {
                declare(g, "tandem_obj_get", "i64 (i64, ptr, i32, i32)");
                char *v = tmp(f);
                emit(f, "%s = call i64 @tandem_obj_get(i64 %s, ptr @%s, i32 %d, i32 %d)",
                     v, obj, msg_const(g, e->as.member.prop), e->line, e->col);
                Val out = {v, REP_I64};
                return out;
            }
            FnNode *fn = e->as.member.fn;
            char *v = emit_call_values(g, f, fn, obj, NULL, 0, true);
            Val out = {v, REP_I64};
            return out;
        }
        case MK_METHOD:
        case MK_STATIC_METHOD:
        case MK_ABSTRACT: {
            // A method used as a value: a bound method.
            declare(g, "tandem_obj_bound", "i64 (i64, ptr)");
            char *v = tmp(f);
            emit(f, "%s = call i64 @tandem_obj_bound(i64 %s, ptr @%s)", v, obj,
                 msg_const(g, e->as.member.prop));
            Val out = {v, REP_I64};
            return out;
        }
        default:
            break;
    }
    if (e->as.member.mayBeMissing) {
        declare(g, "tandem_member_get_optional", "i64 (i64, ptr, i32, i32)");
        char *v = tmp(f);
        emit(f, "%s = call i64 @tandem_member_get_optional(i64 %s, ptr @%s, i32 %d, i32 %d)",
             v, obj, msg_const(g, e->as.member.prop), e->line, e->col);
        Val out = {v, REP_I64};
        return out;
    }
    declare(g, "tandem_member_get", "i64 (i64, ptr, i32, i32)");
    char *v = tmp(f);
    emit(f, "%s = call i64 @tandem_member_get(i64 %s, ptr @%s, i32 %d, i32 %d)", v, obj,
         msg_const(g, e->as.member.prop), e->line, e->col);
    Val out = {v, REP_I64};
    return out;
}

static void emit_store(IRGen *g, FnEmitter *f, Node *target, Val value, int line,
                       int col) {
    if (target->kind == N_NAME) {
        store_sym(g, f, target->as.name.sym, value, line, col);
        return;
    }
    if (target->kind == N_INDEX) {
        Node *base_n = NULL, *row_n = NULL, *col_n = NULL;
        if (nested_index_shape(target, &base_n, &row_n, &col_n)) {
            emit_nested_array_store(g, f, target, value, line, col);
            return;
        }
        Val obj_val = emit_expr(g, f, target->as.index.object);
        Val idx_val = emit_expr(g, f, target->as.index.index);
        Ty *obj_ty = target->as.index.object->t ? target->as.index.object->t : T_unknown;
        Ty *idx_ty = target->as.index.index->t ? target->as.index.index->t : T_unknown;
        if ((obj_ty->k == TY_ARRAY || obj_ty->k == TY_TUPLE) && idx_ty->k == TY_NUMBER) {
            emit_array_store(g, f, target, box(f, obj_val), idx_val, value, idx_ty,
                             line, col);
            return;
        }
        declare(g, "tandem_index_set", "void (i64, i64, i64, i32, i32)");
        // The location is the indexing expression itself, matching the read
        // path, so a range panic names the access and not the assignment.
        emit(f, "call void @tandem_index_set(i64 %s, i64 %s, i64 %s, i32 %d, i32 %d)",
             box(f, obj_val), box(f, idx_val), box(f, value), target->line,
             target->col);
        return;
    }
    Val obj_val = emit_expr(g, f, target->as.member.object);
    char *obj = box(f, obj_val);
    switch (target->as.member.memberKind) {
        case MK_FIELD: {
            char *ptr = tmp(f);
            emit(f, "%s = inttoptr i64 %s to ptr", ptr, ptr_of(f, obj));
            char *slot = tmp(f);
            emit(f, "%s = getelementptr i8, ptr %s, i64 %d", slot, ptr,
                 OFF_INST_FIELDS + 8 * target->as.member.fieldIndex);
            emit(f, "store i64 %s, ptr %s, align 8, !tbaa !%d", box(f, value), slot,
                 1000 + 2 * (target->as.member.fieldIndex % TBAA_FIELDS));
            return;
        }
        case MK_STATIC_FIELD: {
            char *owner_val =
                target->as.member.object->kind == N_THIS
                    ? obj
                    : box(f, read_sym(g, f, target->as.member.owner->sym));
            declare(g, "tandem_class_static_set", "void (i64, i32, i64)");
            emit(f, "call void @tandem_class_static_set(i64 %s, i32 %d, i64 %s)",
                 owner_val, target->as.member.fieldIndex, box(f, value));
            return;
        }
        case MK_SETTER: {
            Node *recv_node = target->as.member.object;
            bool through_super =
                recv_node->kind == N_THIS && recv_node->as.thisExpr.isSuper;
            if (target->as.member.fn->overridden && !through_super) {
                declare(g, "tandem_obj_set", "void (i64, ptr, i64, i32, i32)");
                emit(f, "call void @tandem_obj_set(i64 %s, ptr @%s, i64 %s, i32 %d, i32 %d)",
                     obj, msg_const(g, target->as.member.prop), box(f, value), line,
                     col);
                return;
            }
            char *v = box(f, value);
            emit_call_values(g, f, target->as.member.fn, obj, &v, 1, true);
            return;
        }
        default:
            break;
    }
    declare(g, "tandem_obj_set", "void (i64, ptr, i64, i32, i32)");
    emit(f, "call void @tandem_obj_set(i64 %s, ptr @%s, i64 %s, i32 %d, i32 %d)", obj,
         msg_const(g, target->as.member.prop), box(f, value), line, col);
}

static Val emit_unary(IRGen *g, FnEmitter *f, Node *e) {
    if (e->as.unary.op == OP_INC || e->as.unary.op == OP_DEC)
        return emit_update(g, f, e->as.unary.arg, e->as.unary.op, false, e->line, e->col);
    if (e->as.unary.op == OP_NOT) {
        char *c = emit_cond(g, f, e->as.unary.arg);
        char *out = tmp(f);
        emit(f, "%s = select i1 %s, i64 %s, i64 %s", out, c, u64s(V_FALSE),
             u64s(V_TRUE));
        Val v = {out, REP_I64};
        return v;
    }
    if (e->as.unary.op == OP_TYPEOF) {
        Val arg = emit_expr(g, f, e->as.unary.arg);
        declare(g, "tandem_typeof", "i64 (i64)");
        char *out = tmp(f);
        emit(f, "%s = call i64 @tandem_typeof(i64 %s)", out, box(f, arg));
        Val v = {out, REP_I64};
        return v;
    }
    if (e->as.unary.op == OP_BNOT) {
        Val arg = emit_expr(g, f, e->as.unary.arg);
        declare(g, "tandem_bnot", "i64 (i64)");
        char *out = tmp(f);
        emit(f, "%s = call i64 @tandem_bnot(i64 %s)", out, box(f, arg));
        Val v = {out, REP_I64};
        return v;
    }
    if (e->as.unary.op == OP_DELETE) {
        Node *target = e->as.unary.arg;
        if (target->kind == N_MEMBER) {
            Val obj = emit_expr(g, f, target->as.member.object);
            declare(g, "tandem_delete_member", "i64 (i64, ptr, i32, i32)");
            char *out = tmp(f);
            emit(f,
                 "%s = call i64 @tandem_delete_member(i64 %s, ptr @%s, i32 %d, i32 %d)",
                 out, box(f, obj), msg_const(g, target->as.member.prop), e->line,
                 e->col);
            Val v = {out, REP_I64};
            return v;
        }
        Val obj = emit_expr(g, f, target->as.index.object);
        Val idx = emit_expr(g, f, target->as.index.index);
        declare(g, "tandem_delete_index", "i64 (i64, i64, i32, i32)");
        char *out = tmp(f);
        emit(f, "%s = call i64 @tandem_delete_index(i64 %s, i64 %s, i32 %d, i32 %d)",
             out, box(f, obj), box(f, idx), e->line, e->col);
        Val v = {out, REP_I64};
        return v;
    }
    Val arg = emit_expr(g, f, e->as.unary.arg);
    char *d = unbox(g, f, arg, e->as.unary.arg->t, e->line, e->col);
    char *out = tmp(f);
    emit(f, "%s = fneg double %s", out, d);
    Val v = {out, REP_DOUBLE};
    return v;
}

static Val emit_update(IRGen *g, FnEmitter *f, Node *target, UnOp op, bool postfix,
                       int line, int col) {
    Val current = emit_expr(g, f, target);
    if (current.rep == REP_INT) {
        char *next = tmp(f);
        emit(f, "%s = %s i64 %s, 1", next, op == OP_INC ? "add" : "sub", current.reg);
        Val next_val = {next, REP_INT};
        emit_store(g, f, target, next_val, line, col);
        Val out = {postfix ? current.reg : next, REP_INT};
        return out;
    }
    char *d = unbox(g, f, current, target->t, line, col);
    char *next = tmp(f);
    emit(f, "%s = %s double %s, %s", next, op == OP_INC ? "fadd" : "fsub", d,
         double_lit(1));
    Val next_val = {next, REP_DOUBLE};
    emit_store(g, f, target, next_val, line, col);
    Val out = {postfix ? d : next, REP_DOUBLE};
    return out;
}

// Opens a loop: its exit and continue targets, and the label it answers to.
static void push_loop(FnEmitter *f, char *exit, char *cont) {
    const char *name = f->pendingLabel ? f->pendingLabel : "";
    vec_push(f->breakLabels, exit);
    vec_push(f->continueLabels, cont);
    vec_push(f->loopNames, (char *)name);
    vec_push(f->contNames, (char *)name);
    f->pendingLabel = NULL;
}

static void pop_loop(FnEmitter *f) {
    f->breakLabels.len--;
    f->continueLabels.len--;
    f->loopNames.len--;
    f->contNames.len--;
}

// The index of the loop a label names, or -1. `cont` picks the stack the
// index belongs to: a switch is a break target but never a continue target.
static int labelled_loop(FnEmitter *f, const char *name, bool cont) {
    StrVec *names = cont ? &f->contNames : &f->loopNames;
    for (int i = names->len - 1; i >= 0; i--) {
        if (strcmp(names->data[i], name) == 0) return i;
    }
    return -1;
}

// If an optional access sees null/undefined, jump to the end of the whole
// postfix chain; the chain's result slot still holds undefined.
static void emit_chain_check(FnEmitter *f, const char *boxed) {
    if (f->chainDepth == 0) return;
    int d = f->chainDepth - 1;
    char *cont = label(f, "optcont");
    char *isnull = tmp(f);
    emit(f, "%s = icmp eq i64 %s, %s", isnull, boxed, u64s(V_NULL));
    char *isundef = tmp(f);
    emit(f, "%s = icmp eq i64 %s, %s", isundef, boxed, u64s(V_UNDEF));
    char *nullish = tmp(f);
    emit(f, "%s = or i1 %s, %s", nullish, isnull, isundef);
    cond_br(f, nullish, f->chainEnds[d], cont);
    label_line(f, cont);
}

static Val emit_opt_chain(IRGen *g, FnEmitter *f, Node *e) {
    char *slot = alloca_(f, "i64", str_fmt("optchain%d", f->scratchCount++));
    emit(f, "store i64 %s, ptr %s, align 8", u64s(V_UNDEF), slot);
    char *end = label(f, "optend");
    int d = f->chainDepth++;
    f->chainEnds[d] = end;
    f->chainSlots[d] = slot;

    Val inner = emit_expr(g, f, e->as.optChain.expr);
    if (!f->terminated) {
        emit(f, "store i64 %s, ptr %s, align 8", box(f, inner), slot);
        br(f, end);
    }
    f->chainDepth--;
    label_line(f, end);
    char *out = tmp(f);
    emit(f, "%s = load i64, ptr %s, align 8", out, slot);
    Val v = {out, REP_I64};
    return v;
}

static Val emit_logical(IRGen *g, FnEmitter *f, Node *e) {    Val left = emit_expr(g, f, e->as.logical.left);
    char *av = box(f, left);
    char *rhs = label(f, "logicrhs");
    char *end = label(f, "logicend");
    // The block the left side ends in is the one that branches, and a truth
    // test may split that block: the `&&` on an untyped value now emits an
    // immediate test with its own blocks, so this is read after the condition
    // is emitted and not before.
    char *left_block;
    if (e->as.logical.op == OP_NULLISH) {
        char *isnull = tmp(f);
        emit(f, "%s = icmp eq i64 %s, %s", isnull, av, u64s(V_NULL));
        char *isundef = tmp(f);
        emit(f, "%s = icmp eq i64 %s, %s", isundef, av, u64s(V_UNDEF));
        char *nullish = tmp(f);
        emit(f, "%s = or i1 %s, %s", nullish, isnull, isundef);
        left_block = f->current;
        cond_br(f, nullish, rhs, end);
    } else {
        char *cond = to_cond(g, f, e->as.logical.left, left);
        left_block = f->current;
        if (e->as.logical.op == OP_AND) cond_br(f, cond, rhs, end);
        else cond_br(f, cond, end, rhs);
    }
    label_line(f, rhs);
    Val right = emit_expr(g, f, e->as.logical.right);
    char *bv = box(f, right);
    char *right_block = f->current;
    br(f, end);
    label_line(f, end);
    char *phi = tmp(f);
    emit(f, "%s = phi i64 [ %s, %%%s ], [ %s, %%%s ]", phi, av, left_block, bv,
         right_block);
    Val out = {phi, REP_I64};
    return out;
}

// A select on two doubles written as a select of their bit patterns. The
// backend lowers an i64 select to a conditional move; an f64 select it may
// lower to a data-dependent branch, which is the mispredict the Levenshtein
// inner loop paid on every cell.
static char *select_double(FnEmitter *f, char *cond, char *a, char *b) {
    char *ab = tmp(f);
    emit(f, "%s = bitcast double %s to i64", ab, a);
    char *bb = tmp(f);
    emit(f, "%s = bitcast double %s to i64", bb, b);
    char *bits = tmp(f);
    emit(f, "%s = select i1 %s, i64 %s, i64 %s", bits, cond, ab, bb);
    char *out = tmp(f);
    emit(f, "%s = bitcast i64 %s to double", out, bits);
    return out;
}

// A numeric expression whose evaluation has no side effect and cannot panic:
// names, literals, unary minus and arithmetic or comparisons over those. Reads
// that can panic or allocate (an index) are not here, because a select may
// evaluate both arms where a branch test would have evaluated one.
static bool pure_number_node(Node *e) {
    if (!e) return false;
    switch (e->kind) {
        case N_NUM: return true;
        case N_NAME: return e->as.name.sym != NULL;
        case N_UNARY:
            return e->as.unary.op == OP_NEG && pure_number_node(e->as.unary.arg);
        case N_BINARY: {
            BinOp op = e->as.binary.op;
            if (op == OP_MOD || op == OP_AND || op == OP_OR || op == OP_NULLISH)
                return false;
            return pure_number_node(e->as.binary.left) &&
                   pure_number_node(e->as.binary.right);
        }
        case N_TERNARY:
            return pure_number_node(e->as.ternary.cond) &&
                   pure_number_node(e->as.ternary.then) &&
                   pure_number_node(e->as.ternary.els);
        default: return false;
    }
}

// The operand of a comparison whose two sides are read once and selected
// between. A numeric read is allowed here because the comparison itself
// evaluates it on every path anyway; it is never evaluated a second time.
static bool cmp_operand_node(Node *e) {
    if (!e) return false;
    if (e->kind == N_INDEX) {
        return !e->as.index.optional &&
               cmp_operand_node(e->as.index.index) &&
               e->as.index.object && e->as.index.object->kind == N_NAME &&
               e->as.index.object->as.name.sym != NULL;
    }
    if (e->kind == N_UNARY)
        return e->as.unary.op == OP_NEG &&
               cmp_operand_node(e->as.unary.arg);
    if (e->kind == N_BINARY) {
        BinOp op = e->as.binary.op;
        if (op == OP_MOD || op == OP_AND || op == OP_OR || op == OP_NULLISH)
            return false;
        return cmp_operand_node(e->as.binary.left) &&
               cmp_operand_node(e->as.binary.right);
    }
    if (e->kind == N_TERNARY)
        return cmp_operand_node(e->as.ternary.cond) &&
               cmp_operand_node(e->as.ternary.then) &&
               cmp_operand_node(e->as.ternary.els);
    return pure_number_node(e);
}

static bool same_number_node(Node *a, Node *b) {
    if (a == b) return true;
    if (!a || !b || a->kind != b->kind) return false;
    switch (a->kind) {
        case N_NUM: return a->as.num.value == b->as.num.value;
        case N_NAME:
            return a->as.name.sym && a->as.name.sym == b->as.name.sym;
        case N_UNARY:
            return a->as.unary.op == b->as.unary.op &&
                   same_number_node(a->as.unary.arg, b->as.unary.arg);
        case N_BINARY:
            return a->as.binary.op == b->as.binary.op &&
                   same_number_node(a->as.binary.left, b->as.binary.left) &&
                   same_number_node(a->as.binary.right, b->as.binary.right);
        case N_INDEX:
            return !a->as.index.optional && !b->as.index.optional &&
                   same_number_node(a->as.index.object, b->as.index.object) &&
                   same_number_node(a->as.index.index, b->as.index.index);
        case N_TERNARY:
            return same_number_node(a->as.ternary.cond, b->as.ternary.cond) &&
                   same_number_node(a->as.ternary.then, b->as.ternary.then) &&
                   same_number_node(a->as.ternary.els, b->as.ternary.els);
        default: return false;
    }
}

// Whether `sym` is read anywhere in `e`. Used to keep an eagerly evaluated
// ternary arm to leaves the condition has already read, so no binding is read
// on a path that did not read it before.
static bool node_has_sym(Node *e, Sym *sym) {
    if (!e) return false;
    if (e->kind == N_NAME) return e->as.name.sym == sym;
    if (e->kind == N_INDEX)
        return node_has_sym(e->as.index.object, sym) ||
               node_has_sym(e->as.index.index, sym);
    if (e->kind == N_UNARY) return node_has_sym(e->as.unary.arg, sym);
    if (e->kind == N_BINARY)
        return node_has_sym(e->as.binary.left, sym) ||
               node_has_sym(e->as.binary.right, sym);
    if (e->kind == N_TERNARY)
        return node_has_sym(e->as.ternary.cond, sym) ||
               node_has_sym(e->as.ternary.then, sym) ||
               node_has_sym(e->as.ternary.els, sym);
    return false;
}

static bool arm_backed_by_cond(Node *arm, Node *cond) {
    if (!arm) return false;
    if (arm->kind == N_NUM) return true;
    if (arm->kind == N_NAME)
        return arm->as.name.sym && node_has_sym(cond, arm->as.name.sym);
    if (arm->kind == N_UNARY)
        return arm_backed_by_cond(arm->as.unary.arg, cond);
    if (arm->kind == N_BINARY)
        return arm_backed_by_cond(arm->as.binary.left, cond) &&
               arm_backed_by_cond(arm->as.binary.right, cond);
    return false;
}

static char *emit_str_char_weight(IRGen *g, FnEmitter *f, Node *cond, bool neg);

static Val emit_ternary(IRGen *g, FnEmitter *f, Node *e) {
    Node *tnode = e->as.ternary.then;
    Node *enode = e->as.ternary.els;
    Node *tcond = e->as.ternary.cond;
    Ty *ty = e->t ? e->t : T_unknown;
    if (ty->k == TY_NUMBER && tnode && enode && tnode->kind == N_NUM &&
        enode->kind == N_NUM) {
        double av = tnode->as.num.value, bv = enode->as.num.value;
        char *out;
        if (tcond && tcond->kind == N_BINARY &&
            (tcond->as.binary.op == OP_EQ || tcond->as.binary.op == OP_SEQ ||
             tcond->as.binary.op == OP_NE || tcond->as.binary.op == OP_SNE) &&
            is_string_index(tcond->as.binary.left) &&
            is_string_index(tcond->as.binary.right)) {
            // `a[i] === b[j] ? 0 : 1` in an edit distance: the weight is the
            // mismatch 0.0/1.0 from the character codes, which never becomes
            // the f64 select the backend turns into a branch.
            bool neg = tcond->as.binary.op == OP_NE ||
                       tcond->as.binary.op == OP_SNE;
            char *w = emit_str_char_weight(g, f, tcond, neg);
            if (av == bv) {
                out = double_lit(av);
            } else {
                char *d = tmp(f);
                emit(f, "%s = fmul double %s, %s", d, w, double_lit(bv - av));
                out = tmp(f);
                emit(f, "%s = fadd double %s, %s", out, d, double_lit(av));
            }
        } else {
            Val cv = emit_expr(g, f, tcond);
            char *cnd = to_cond(g, f, tcond, cv);
            out = select_double(f, cnd, double_lit(av), double_lit(bv));
        }
        Val v = {out, REP_DOUBLE};
        return v;
    }
    if (ty->k == TY_NUMBER && pure_number_node(tnode) && pure_number_node(enode) &&
        arm_backed_by_cond(tnode, tcond) && arm_backed_by_cond(enode, tcond)) {
        Val cv = emit_expr(g, f, e->as.ternary.cond);
        char *cnd = to_cond(g, f, e->as.ternary.cond, cv);
        Val av = emit_expr(g, f, tnode);
        char *ad = unbox(g, f, av, tnode->t ? tnode->t : T_f64, tnode->line,
                         tnode->col);
        Val bv = emit_expr(g, f, enode);
        char *bd = unbox(g, f, bv, enode->t ? enode->t : T_f64, enode->line,
                         enode->col);
        char *out = select_double(f, cnd, ad, bd);
        Val v = {out, REP_DOUBLE};
        return v;
    }
    char *cond = emit_cond(g, f, e->as.ternary.cond);
    char *then = label(f, "ternthen");
    char *els = label(f, "ternelse");
    char *end = label(f, "ternend");
    cond_br(f, cond, then, els);
    label_line(f, then);
    Val a = emit_expr(g, f, e->as.ternary.then);
    char *av = box(f, a);
    char *then_block = f->current;
    br(f, end);
    label_line(f, els);
    Val b = emit_expr(g, f, e->as.ternary.els);
    char *bv = box(f, b);
    char *else_block = f->current;
    br(f, end);
    label_line(f, end);
    char *phi = tmp(f);
    emit(f, "%s = phi i64 [ %s, %%%s ], [ %s, %%%s ]", phi, av, then_block, bv,
         else_block);
    Val out = {phi, REP_I64};
    return out;
}

static char *is_number(FnEmitter *f, const char *boxed) {
    char *hi = tmp(f);
    emit(f, "%s = lshr i64 %s, 48", hi, boxed);
    char *sub = tmp(f);
    emit(f, "%s = add i64 %s, %s", sub, hi, u64s(TAG_BIAS));
    char *out = tmp(f);
    emit(f, "%s = icmp ugt i64 %s, 3", out, sub);
    return out;
}


// A remainder of two doubles lowers to a call into libm's fmod, which costs
// more than the rest of the operation put together. Almost every `%` in real
// code has whole-number operands, and for those the integer remainder is
// exactly the same value, so try that first and keep fmod for the rest.
//
// The fast path needs both operands to be whole numbers inside the range of
// an integer. The range test has to come first: the conversion is undefined
// outside that range. It also rejects NaN and the infinities, because every
// comparison with them is false.
//
// Returns the remainder; *def_label is set to the block the value lives in,
// so a caller that merges this with another path knows which block to name
// as the predecessor.
static char *emit_mod(IRGen *g, FnEmitter *f, char *a, char *b, char **def_label) {
    char *whole = label(f, "modwhole");
    char *fast = label(f, "modfast");
    char *slow = label(f, "modslow");
    char *end = label(f, "modend");

    // The divisor must not be zero: fmod(x, 0) is NaN.
    char *bZero = tmp(f);
    emit(f, "%s = fcmp one double %s, %s", bZero, b, double_lit(0.0));
    // Both operands must be within the range of an integer.
    char *aBits = tmp(f);
    emit(f, "%s = bitcast double %s to i64", aBits, a);
    char *aAbs = tmp(f);
    emit(f, "%s = and i64 %s, %s", aAbs, aBits, u64s(0x7FFFFFFFFFFFFFFFULL));
    char *aAbsD = tmp(f);
    emit(f, "%s = bitcast i64 %s to double", aAbsD, aAbs);
    char *aRange = tmp(f);
    emit(f, "%s = fcmp olt double %s, %s", aRange, aAbsD,
         double_lit(9223372036854775808.0));
    char *bBits = tmp(f);
    emit(f, "%s = bitcast double %s to i64", bBits, b);
    char *bAbs = tmp(f);
    emit(f, "%s = and i64 %s, %s", bAbs, bBits, u64s(0x7FFFFFFFFFFFFFFFULL));
    char *bAbsD = tmp(f);
    emit(f, "%s = bitcast i64 %s to double", bAbsD, bAbs);
    char *bRange = tmp(f);
    emit(f, "%s = fcmp olt double %s, %s", bRange, bAbsD,
         double_lit(9223372036854775808.0));
    char *ok1 = tmp(f);
    emit(f, "%s = and i1 %s, %s", ok1, aRange, bRange);
    char *ok = tmp(f);
    emit(f, "%s = and i1 %s, %s", ok, ok1, bZero);
    cond_br(f, ok, whole, slow);

    // In range, so the conversion is defined. A whole number survives the
    // round trip through an integer unchanged; anything else does not.
    label_line(f, whole);
    char *ai = tmp(f);
    emit(f, "%s = fptosi double %s to i64", ai, a);
    char *bi = tmp(f);
    emit(f, "%s = fptosi double %s to i64", bi, b);
    char *af = tmp(f);
    emit(f, "%s = sitofp i64 %s to double", af, ai);
    char *bf = tmp(f);
    emit(f, "%s = sitofp i64 %s to double", bf, bi);
    char *aWhole = tmp(f);
    emit(f, "%s = fcmp oeq double %s, %s", aWhole, af, a);
    char *bWhole = tmp(f);
    emit(f, "%s = fcmp oeq double %s, %s", bWhole, bf, b);
    char *ok2 = tmp(f);
    emit(f, "%s = and i1 %s, %s", ok2, aWhole, bWhole);
    cond_br(f, ok2, fast, slow);

    label_line(f, fast);
    char *r = tmp(f);
    emit(f, "%s = srem i64 %s, %s", r, ai, bi);
    char *vfast = tmp(f);
    emit(f, "%s = sitofp i64 %s to double", vfast, r);
    br(f, end);

    label_line(f, slow);
    char *vslow = tmp(f);
    emit(f, "%s = frem double %s, %s", vslow, a, b);
    br(f, end);

    label_line(f, end);
    char *phi = tmp(f);
    emit(f, "%s = phi double [ %s, %%%s ], [ %s, %%%s ]", phi, vfast, fast, vslow,
         slow);
    if (def_label) *def_label = end;
    return phi;
}

// `a[i] === b[j]` where both operands are strings, as one comparison of two
// bytes. The general case is a call; the ASCII case, which is every text
// workload this is meant to be fast at, is a load and an integer compare with
// no call at all. A call in the loop body also stops the optimiser hoisting the
// array headers, which is what keeps this out of C's league otherwise.
static char *strbyte_lookup(FnEmitter *f, Node *index) {
    if (!index) return NULL;
    for (int i = f->nstrbytes - 1; i >= 0; i--)
        if (f->strbytes[i].index == index) return f->strbytes[i].byte;
    return NULL;
}

static char *emit_str_char_eq(IRGen *g, FnEmitter *f, char *a, char *ai, char *b,
                              char *bi, Sym *sym_a, Sym *sym_b, Node *node_a,
                              Node *node_b, Node *obj_a, Node *obj_b,
                              bool as_weight, bool neg) {
    // The code point index has to be an integer inside the string, and both
    // strings have to be known ASCII: then the code-point index is the byte
    // offset. Anything else takes the runtime call.
    //
    // The domain tests run on the doubles and the conversion comes after them:
    // fptosi of a double outside the integer range is poison, so converting
    // first would make `a[1e300] === b[0]` a latent wrong read rather than a
    // comparison that falls to the runtime.
    //
    // Everything about a string except the index -- where its bytes are, how
    // long it is, whether it is ASCII -- is the same on every iteration, and a
    // loop this cell is inside has usually loaded all three in its preheader
    // (hoist_string_headers). When it has, the header loads and the flag test
    // are not emitted at all; when it has not, this is what it always was.
    char *ok[8];
    int nok = 0;
    char *idx[2];
    char *len_d[2];
    char *data[2];
    char *ascii[2];
    Sym *syms[2];
    idx[0] = ai;
    idx[1] = bi;
    syms[0] = sym_a;
    syms[1] = sym_b;
    Node *objs[2] = {obj_a, obj_b};
    // The code-point length of a side that is an ASCII literal, or -1 when it is
    // not known: a constant here lets the range test fold away instead of
    // comparing against a length loaded from the string.
    long known_len[2] = {-1, -1};
    for (int k = 0; k < 2; k++) {
        int at = -1;
        bool hoisted = syms[k] && str_head_lookup(f, syms[k], &at);
        if (hoisted) {
            len_d[k] = f->strheads[at].len_d;
            data[k] = f->strheads[at].data;
            ascii[k] = f->strheads[at].ascii;
        } else if (str_lit_lookup(f, objs[k], &len_d[k], &data[k], &ascii[k],
                                  &known_len[k])) {
            // A literal's header, loaded once in the preheader: a literal cannot
            // be rebound, so there is nothing to prove and nothing to guard.
        } else {
            // The fast path dereferences a header, so both sides have to be a
            // heap string: a short string (or anything else) takes the runtime
            // call below through the guard's false arm.
            const char *boxed = k == 0 ? a : b;
            char *hiv = tmp(f);
            emit(f, "%s = lshr i64 %s, 48", hiv, boxed);
            char *isptr = tmp(f);
            emit(f, "%s = icmp eq i64 %s, %s", isptr, hiv, u64s(0x7FFAULL));
            char *intake = f->current;
            char *hd = label(f, "cheaphead");
            char *cont = label(f, "cheapcont");
            cond_br(f, isptr, hd, cont);
            label_line(f, hd);
            char *pp = tmp(f);
            emit(f, "%s = and i64 %s, %s", pp, boxed, u64s(MASK48));
            char *objp = tmp(f);
            emit(f, "%s = inttoptr i64 %s to ptr", objp, pp);
            char *otag = tmp(f);
            emit(f, "%s = load i32, ptr %s, align 4", otag, objp);
            char *isstrh = tmp(f);
            emit(f, "%s = icmp eq i32 %s, 1", isstrh, otag);
            char *len_slot = tmp(f);
            emit(f, "%s = getelementptr i8, ptr %s, i64 %d", len_slot, objp,
                 OFF_STR_LEN);
            char *len = tmp(f);
            emit(f, "%s = load i32, ptr %s, align 4", len, len_slot);
            char *len_d_h = tmp(f);
            emit(f, "%s = uitofp i32 %s to double", len_d_h, len);
            char *cap_slot = tmp(f);
            emit(f, "%s = getelementptr i8, ptr %s, i64 %d", cap_slot, objp,
                 OFF_STR_CAP);
            char *cap = tmp(f);
            emit(f, "%s = load i32, ptr %s, align 4", cap, cap_slot);
            char *ascii_bits = tmp(f);
            emit(f, "%s = and i32 %s, %u", ascii_bits, cap, (unsigned)STR_ASCII);
            char *ascii_h = tmp(f);
            emit(f, "%s = icmp ne i32 %s, 0", ascii_h, ascii_bits);
            char *data_h = tmp(f);
            emit(f, "%s = getelementptr i8, ptr %s, i64 %d", data_h, objp,
                 STR_HEADER_BYTES);
            char *hdb = f->current;
            br(f, cont);
            label_line(f, cont);
            len_d[k] = tmp(f);
            emit(f, "%s = phi double [ 0.0, %%%s ], [ %s, %%%s ]", len_d[k],
                 intake, len_d_h, hdb);
            ascii[k] = tmp(f);
            emit(f, "%s = phi i1 [ false, %%%s ], [ %s, %%%s ]", ascii[k], intake,
                 ascii_h, hdb);
            data[k] = tmp(f);
            emit(f, "%s = phi ptr [ null, %%%s ], [ %s, %%%s ]", data[k], intake,
                 data_h, hdb);
            char *hok = tmp(f);
            emit(f, "%s = phi i1 [ false, %%%s ], [ %s, %%%s ]", hok, intake,
                 isstrh, hdb);
            ok[nok++] = hok;
        }
        // The loop's guard may already have proved this subscript's whole
        // domain for every iteration, in which case the fast copy reads the
        // byte with no domain test at all. The slow copy is emitted after the
        // guard's proof is popped, so it always tests.
        char *in_domain = NULL;
        Node *idxn = k == 0 ? node_a : node_b;
        bool ascii_proven = syms[k] && str_ascii_proven(f, syms[k]);
        if (idxn && str_index_unchecked(f, idxn)) {
            if (!ascii_proven) ok[nok++] = ascii[k];
            continue;
        }
        char *non_negative = tmp(f);
        emit(f, "%s = fcmp oge double %s, %s", non_negative, idx[k], double_lit(0));
        char *bound = known_len[k] >= 0 ? double_lit((double)known_len[k]) : len_d[k];
        char *below = tmp(f);
        emit(f, "%s = fcmp olt double %s, %s", below, idx[k], bound);
        in_domain = tmp(f);
        emit(f, "%s = and i1 %s, %s", in_domain, non_negative, below);
        if (ascii_proven) {
            ok[nok++] = in_domain;
        } else {
            char *ok1 = tmp(f);
            emit(f, "%s = and i1 %s, %s", ok1, in_domain, ascii[k]);
            ok[nok++] = ok1;
        }
    }
    char *guard;
    if (nok == 0) {
        guard = arena_strdup("true");
    } else {
        guard = ok[0];
        for (int i = 1; i < nok; i++) {
            char *both = tmp(f);
            emit(f, "%s = and i1 %s, %s", both, guard, ok[i]);
            guard = both;
        }
    }

    if (as_weight &&
        (!index_is_whole(f, node_a) || !index_is_whole(f, node_b)))
        guard = arena_strdup("false");
    char *fast = label(f, "chareqascii");
    char *slow = label(f, "chareqcall");
    char *done = label(f, "chareqdone");
    cond_br(f, guard, fast, slow);

    label_line(f, fast);
    char *fastval = NULL;
    if (as_weight) {
        // The weight is the mismatch 0.0/1.0, read from a 256-entry table by
        // the exclusive-or of the two character codes. A boolean converted to
        // double any other way -- even through clamp(|a-b|, 1) -- is folded by
        // InstCombine back into `select double 0.0, 1.0`, which the backend
        // lowers to a data-dependent branch; a table load stays a load. Both
        // indices are whole here (the guard insists), so the bytes decide.
        char *ia = NULL;
        if (!shadow_index(f, node_a, &ia)) {
            ia = tmp(f);
            emit(f, "%s = fptosi double %s to i64", ia, ai);
        }
        char *ib = NULL;
        if (!shadow_index(f, node_b, &ib)) {
            ib = tmp(f);
            emit(f, "%s = fptosi double %s to i64", ib, bi);
        }
        char *ca = strbyte_lookup(f, node_a);
        if (!ca) {
            char *pa = tmp(f);
            emit(f, "%s = getelementptr i8, ptr %s, i64 %s", pa, data[0], ia);
            ca = tmp(f);
            emit(f, "%s = load i8, ptr %s, align 1", ca, pa);
        }
        char *cb = strbyte_lookup(f, node_b);
        if (!cb) {
            char *pb = tmp(f);
            emit(f, "%s = getelementptr i8, ptr %s, i64 %s", pb, data[1], ib);
            cb = tmp(f);
            emit(f, "%s = load i8, ptr %s, align 1", cb, pb);
        }
        char *xr = tmp(f);
        emit(f, "%s = xor i8 %s, %s", xr, ca, cb);
        char *ix = tmp(f);
        emit(f, "%s = zext i8 %s to i64", ix, xr);
        add_global_once(g, "@tandem_char_cost", "[256 x double]",
                        "external global", "0");
        char *tp = tmp(f);
        emit(f, "%s = getelementptr [256 x double], ptr @tandem_char_cost, i64 0, "
                "i64 %s", tp, ix);
        char *w = tmp(f);
        emit(f, "%s = load double, ptr %s, align 8", w, tp);
        if (neg) {
            char *inv = tmp(f);
            emit(f, "%s = fsub double 0x3FF0000000000000, %s", inv, w);
            fastval = inv;
        } else {
            fastval = w;
        }
    }
    char *eqfast = NULL;
    if (!as_weight) {
        char *eqf = tmp(f);
        eqfast = eqf;
        // Both indices are proven inside their strings here, so the conversion
        // below cannot be poison and the round trip is a whole test: a
        // fractional index addresses no character, and two of those are equal
        // to each other and to nothing else, which is what reference semantics
        // answer. A subscript the loop proved whole needs no test at all -- an
        // edit distance reads its own counter with an offset -- so the row does
        // not pay for this.
        bool need_a = !index_is_whole(f, node_a);
        bool need_b = !index_is_whole(f, node_b);
        char *ia = NULL;
        if (!shadow_index(f, node_a, &ia)) {
            ia = tmp(f);
            emit(f, "%s = fptosi double %s to i64", ia, ai);
        }
        char *ib = NULL;
        if (!shadow_index(f, node_b, &ib)) {
            ib = tmp(f);
            emit(f, "%s = fptosi double %s to i64", ib, bi);
        }
        char *ca = strbyte_lookup(f, node_a);
        if (!ca) {
            char *pa = tmp(f);
            emit(f, "%s = getelementptr i8, ptr %s, i64 %s", pa, data[0], ia);
            ca = tmp(f);
            emit(f, "%s = load i8, ptr %s, align 1", ca, pa);
        }
        char *cb = strbyte_lookup(f, node_b);
        if (!cb) {
            char *pb = tmp(f);
            emit(f, "%s = getelementptr i8, ptr %s, i64 %s", pb, data[1], ib);
            cb = tmp(f);
            emit(f, "%s = load i8, ptr %s, align 1", cb, pb);
        }
        char *bytes = tmp(f);
        emit(f, "%s = icmp eq i8 %s, %s", bytes, ca, cb);
        char *whole[2] = {NULL, NULL};
        if (need_a) {
            char *back = tmp(f);
            emit(f, "%s = sitofp i64 %s to double", back, ia);
            whole[0] = tmp(f);
            emit(f, "%s = fcmp oeq double %s, %s", whole[0], back, ai);
        }
        if (need_b) {
            char *back = tmp(f);
            emit(f, "%s = sitofp i64 %s to double", back, ib);
            whole[1] = tmp(f);
            emit(f, "%s = fcmp oeq double %s, %s", whole[1], back, bi);
        }
        if (need_a && need_b) {
            char *both = tmp(f);
            emit(f, "%s = and i1 %s, %s", both, whole[0], whole[1]);
            char *na = tmp(f);
            emit(f, "%s = xor i1 %s, true", na, whole[0]);
            char *nb = tmp(f);
            emit(f, "%s = xor i1 %s, true", nb, whole[1]);
            char *neither = tmp(f);
            emit(f, "%s = and i1 %s, %s", neither, na, nb);
            // Both whole: the bytes decide. Otherwise the only way they are
            // equal is two missing characters, which is `neither`.
            emit(f, "%s = select i1 %s, i1 %s, i1 %s", eqfast, both, bytes,
                 neither);
        } else if (need_a || need_b) {
            emit(f, "%s = select i1 %s, i1 %s, i1 false", eqfast,
                 whole[need_a ? 0 : 1], bytes);
        } else {
            emit(f, "%s = icmp eq i8 %s, %s", eqfast, ca, cb);
        }
    }
    br(f, done);

    label_line(f, slow);
    declare(g, "tandem_str_char_eq", "i1 (i64, double, i64, double)");
    char *eqslow = tmp(f);
    emit(f, "%s = call i1 @tandem_str_char_eq(i64 %s, double %s, i64 %s, double %s)",
         eqslow, a, ai, b, bi);
    char *slowval = eqslow;
    if (as_weight) {
        char *m = tmp(f);
        emit(f, "%s = select i1 %s, double 0.0, double 1.0", m, eqslow);
        if (neg) {
            char *inv = tmp(f);
            emit(f, "%s = fsub double 0x3FF0000000000000, %s", inv, m);
            slowval = inv;
        } else {
            slowval = m;
        }
    }
    br(f, done);

    label_line(f, done);
    if (as_weight) {
        char *w = tmp(f);
        emit(f, "%s = phi double [ %s, %%%s ], [ %s, %%%s ]", w, fastval, fast,
             slowval, slow);
        return w;
    }
    char *eq = tmp(f);
    emit(f, "%s = phi i1 [ %s, %%%s ], [ %s, %%%s ]", eq, eqfast, fast, eqslow, slow);
    return eq;
}

static char *emit_str_char_weight(IRGen *g, FnEmitter *f, Node *cond, bool neg) {
    Node *left = cond->as.binary.left, *right = cond->as.binary.right;
    char *a = box(f, emit_expr(g, f, left->as.index.object));
    char *ai = unbox(g, f, emit_expr(g, f, left->as.index.index),
                     left->as.index.index->t, left->line, left->col);
    char *b = box(f, emit_expr(g, f, right->as.index.object));
    char *bi = unbox(g, f, emit_expr(g, f, right->as.index.index),
                     right->as.index.index->t, right->line, right->col);
    Sym *la = left->as.index.object->kind == N_NAME
                  ? left->as.index.object->as.name.sym
                  : NULL;
    Sym *rb = right->as.index.object->kind == N_NAME
                  ? right->as.index.object->as.name.sym
                  : NULL;
    return emit_str_char_eq(g, f, a, ai, b, bi, la, rb, left->as.index.index,
                            right->as.index.index, left->as.index.object,
                            right->as.index.object, true, neg);
}

// The static range of a numeric expression built from loop counters the guard
// proved whole and integer literals. A false return is not "not an integer";
// it is "not proved safe to carry in an i64".
static bool int_expr_range(FnEmitter *f, Node *e, long long *lo, long long *hi) {
    if (!e) return false;
    if (e->kind == N_NUM) {
        double v = e->as.num.value;
        if (v != (double)(long long)v) return false;
        long long n = (long long)v;
        if (n < -INT_LOOP_SAFE || n > INT_LOOP_SAFE) return false;
        *lo = *hi = n;
        return true;
    }
    if (e->kind == N_NAME) {
        if (int_var_find(f, e->as.name.sym) < 0) return false;
        *lo = -INT_LOOP_SAFE;
        *hi = INT_LOOP_SAFE;
        return true;
    }
    if (e->kind == N_UNARY && e->as.unary.op == OP_NEG) {
        long long al, ah;
        if (!int_expr_range(f, e->as.unary.arg, &al, &ah)) return false;
        if (al == -INT_LOOP_SAFE * 4 || ah == INT_LOOP_SAFE * 4) return false;
        *lo = -ah;
        *hi = -al;
        return true;
    }
    if (e->kind == N_BINARY &&
        (e->as.binary.op == OP_ADD || e->as.binary.op == OP_SUB ||
         e->as.binary.op == OP_MUL)) {
        long long al, ah, bl, bh;
        if (!int_expr_range(f, e->as.binary.left, &al, &ah)) return false;
        if (!int_expr_range(f, e->as.binary.right, &bl, &bh)) return false;
        long long rl, rh;
        if (e->as.binary.op == OP_ADD) {
            rl = al + bl;
            rh = ah + bh;
        } else if (e->as.binary.op == OP_SUB) {
            rl = al - bh;
            rh = ah - bl;
        } else {
            __int128 p0 = (__int128)al * bl;
            __int128 p1 = (__int128)al * bh;
            __int128 p2 = (__int128)ah * bl;
            __int128 p3 = (__int128)ah * bh;
            __int128 mn = p0, mx = p0;
            __int128 all[4] = {p0, p1, p2, p3};
            for (int i = 1; i < 4; i++) {
                if (all[i] < mn) mn = all[i];
                if (all[i] > mx) mx = all[i];
            }
            if (mn < -(INT_LOOP_SAFE * 4LL) || mx > INT_LOOP_SAFE * 4LL) return false;
            rl = (long long)mn;
            rh = (long long)mx;
        }
        if (rl < -INT_LOOP_SAFE * 4 || rh > INT_LOOP_SAFE * 4) return false;
        *lo = rl;
        *hi = rh;
        return true;
    }
    return false;
}

// Emit a proven-range integer expression as an i64 and return its register.
static char *emit_int_expr(IRGen *g, FnEmitter *f, Node *e) {
    if (e->kind == N_NUM)
        return str_fmt("%lld", (long long)e->as.num.value);
    if (e->kind == N_NAME) {
        int iv = int_var_find(f, e->as.name.sym);
        char *v = tmp(f);
        emit(f, "%s = load i64, ptr %s, align 8", v, f->intvars[iv].slot);
        return v;
    }
    if (e->kind == N_UNARY && e->as.unary.op == OP_NEG) {
        char *a = emit_int_expr(g, f, e->as.unary.arg);
        char *o = tmp(f);
        emit(f, "%s = sub i64 0, %s", o, a);
        return o;
    }
    if (e->kind == N_BINARY) {
        char *a = emit_int_expr(g, f, e->as.binary.left);
        char *b = emit_int_expr(g, f, e->as.binary.right);
        const char *inst = e->as.binary.op == OP_ADD   ? "add"
                           : e->as.binary.op == OP_SUB ? "sub"
                                                       : "mul";
        char *o = tmp(f);
        emit(f, "%s = %s i64 %s, %s", o, inst, a, b);
        return o;
    }
    // A caller only reaches this after int_expr_range accepted the shape.
    Val v = emit_expr(g, f, e);
    char *d = unbox(g, f, v, e->t, e->line, e->col);
    char *o = tmp(f);
    emit(f, "%s = fptosi double %s to i64", o, d);
    return o;
}

// The predicate an ordered comparison keeps, for the integer arm.
static const char *int_cmp_pred(BinOp op, bool *ordered) {
    *ordered = true;
    switch (op) {
        case OP_LT: return "slt";
        case OP_LE: return "sle";
        case OP_GT: return "sgt";
        case OP_GE: return "sge";
        case OP_EQ:
        case OP_SEQ: return "eq";
        case OP_NE:
        case OP_SNE: return "ne";
        default: *ordered = false; return NULL;
    }
}

static Val emit_binary(IRGen *g, FnEmitter *f, BinOp op, Node *left, Node *right,
                       int line, int col) {
    // `a[i] === b[j]` on strings compares two code points. Emitting that
    // directly removes two one-character results and a string comparison from
    // every iteration of an edit-distance or matching loop.
    if ((op == OP_EQ || op == OP_SEQ || op == OP_NE || op == OP_SNE) &&
        is_string_index(left) && is_string_index(right)) {
        char *a = box(f, emit_expr(g, f, left->as.index.object));
        char *ai = unbox(g, f, emit_expr(g, f, left->as.index.index),
                         left->as.index.index->t, left->line, left->col);
        char *b = box(f, emit_expr(g, f, right->as.index.object));
        char *bi = unbox(g, f, emit_expr(g, f, right->as.index.index),
                         right->as.index.index->t, right->line, right->col);
        Sym *la = left->as.index.object->kind == N_NAME
                      ? left->as.index.object->as.name.sym
                      : NULL;
        Sym *rb = right->as.index.object->kind == N_NAME
                      ? right->as.index.object->as.name.sym
                      : NULL;
        // The *index* expressions, which is what the whole test asks about.
        char *eq = emit_str_char_eq(g, f, a, ai, b, bi, la, rb,
                                    left->as.index.index, right->as.index.index,
                                    left->as.index.object, right->as.index.object,
                                    false, false);
        bool neg = op == OP_NE || op == OP_SNE;
        char *out = tmp(f);
        emit(f, "%s = select i1 %s, i64 %s, i64 %s", out, eq,
             u64s(neg ? V_FALSE : V_TRUE), u64s(neg ? V_TRUE : V_FALSE));
        Val v = {out, REP_I64};
        return v;
    }

    Ty *lt = left->t ? left->t : T_unknown;
    Ty *rt = right->t ? right->t : T_unknown;
    bool arithmetic = op == OP_ADD || op == OP_SUB || op == OP_MUL || op == OP_DIV ||
                      op == OP_MOD;
    bool comparison = op == OP_LT || op == OP_GT || op == OP_LE || op == OP_GE;
    // Arithmetic on proven-range integers stays in i64: the guard's bound on
    // the loop counter is what makes the result provably in range, and the
    // conversions to and from the language's double happen only where a value
    // leaves the loop's integer world.
    if ((arithmetic || comparison) && lt->k == TY_NUMBER && rt->k == TY_NUMBER) {
        long long llo, lhi, rlo, rhi;
        bool lint = int_expr_range(f, left, &llo, &lhi);
        bool rint = int_expr_range(f, right, &rlo, &rhi);
        if (lint && rint && (op == OP_ADD || op == OP_SUB || op == OP_MUL)) {
            char *a = emit_int_expr(g, f, left);
            char *b = emit_int_expr(g, f, right);
            const char *inst = op == OP_ADD   ? "add"
                               : op == OP_SUB ? "sub"
                                              : "mul";
            char *out = tmp(f);
            emit(f, "%s = %s i64 %s, %s", out, inst, a, b);
            Val v = {out, REP_INT};
            return v;
        }
        if (lint && rint && comparison) {
            char *a = emit_int_expr(g, f, left);
            char *b = emit_int_expr(g, f, right);
            const char *pred = op == OP_LT   ? "slt"
                               : op == OP_GT ? "sgt"
                               : op == OP_LE ? "sle"
                                             : "sge";
            char *cmp = tmp(f);
            emit(f, "%s = icmp %s i64 %s, %s", cmp, pred, a, b);
            char *boxed = tmp(f);
            emit(f, "%s = select i1 %s, i64 %s, i64 %s", boxed, cmp,
                 u64s(V_TRUE), u64s(V_FALSE));
            Val v = {boxed, REP_I64};
            return v;
        }
    }

    Val lv = emit_expr(g, f, left);
    Val rv = emit_expr(g, f, right);

    if (op == OP_ADD && (lt->k == TY_STRING || rt->k == TY_STRING)) {
        char *out = tmp(f);
        // `"k" + n`: both operand types are known, so the case can be named
        // rather than discovered by the general concatenation. Ordered text
        // first, which is how a key is built and the order the digit writer
        // takes without a temporary.
        if (lt->k == TY_STRING && rt->k == TY_NUMBER) {
            declare(g, "tandem_str_concat_text_num", "i64 (i64, i64)");
            emit(f, "%s = call i64 @tandem_str_concat_text_num(i64 %s, i64 %s)", out,
                 box(f, lv), box(f, rv));
            Val v = {out, REP_I64};
            return v;
        }
        if (lt->k == TY_NUMBER && rt->k == TY_STRING) {
            declare(g, "tandem_str_concat_num_text", "i64 (i64, i64)");
            emit(f, "%s = call i64 @tandem_str_concat_num_text(i64 %s, i64 %s)", out,
                 box(f, lv), box(f, rv));
            Val v = {out, REP_I64};
            return v;
        }
        declare(g, "tandem_str_concat", "i64 (i64, i64)");
        emit(f, "%s = call i64 @tandem_str_concat(i64 %s, i64 %s)", out, box(f, lv),
             box(f, rv));
        Val v = {out, REP_I64};
        return v;
    }

    if (op == OP_EQ || op == OP_NE || op == OP_SEQ || op == OP_SNE) {
        bool strict = op == OP_SEQ || op == OP_SNE;
        char *eq;
        if (lt->k == TY_NUMBER && rt->k == TY_NUMBER) {
            char *a = unbox(g, f, lv, lt, line, col);
            char *b = unbox(g, f, rv, rt, line, col);
            eq = tmp(f);
            emit(f, "%s = fcmp oeq double %s, %s", eq, a, b);
        } else if (lt->k == TY_STRING && rt->k == TY_STRING) {
            declare(g, "tandem_str_eq", "i1 (i64, i64)");
            eq = tmp(f);
            emit(f, "%s = call i1 @tandem_str_eq(i64 %s, i64 %s)", eq, box(f, lv),
                 box(f, rv));
        } else if (strict && (lt->k == TY_BOOLEAN || lt->k == TY_NULL ||
                              lt->k == TY_UNDEFINED) &&
                   lt->k == rt->k) {
            eq = tmp(f);
            emit(f, "%s = icmp eq i64 %s, %s", eq, box(f, lv), box(f, rv));
        } else {
            const char *name = strict ? "tandem_strict_eq" : "tandem_loose_eq";
            declare(g, name, "i1 (i64, i64)");
            eq = tmp(f);
            emit(f, "%s = call i1 @%s(i64 %s, i64 %s)", eq, name, box(f, lv),
                 box(f, rv));
        }
        bool neg = op == OP_NE || op == OP_SNE;
        char *out = tmp(f);
        emit(f, "%s = select i1 %s, i64 %s, i64 %s", out, eq,
             u64s(neg ? V_FALSE : V_TRUE), u64s(neg ? V_TRUE : V_FALSE));
        Val v = {out, REP_I64};
        return v;
    }

    if ((arithmetic || comparison) && lt->k == TY_NUMBER && rt->k == TY_NUMBER) {
        char *a = unbox(g, f, lv, lt, line, col);
        char *b = unbox(g, f, rv, rt, line, col);
        if (arithmetic) {
            if (op == OP_MOD) {
                char *out = emit_mod(g, f, a, b, NULL);
                Val v = {out, REP_DOUBLE};
                return v;
            }
            char *out = tmp(f);
            const char *inst = op == OP_ADD   ? "fadd"
                               : op == OP_SUB ? "fsub"
                               : op == OP_MUL ? "fmul"
                                              : "fdiv";
            emit(f, "%s = %s double %s, %s", out, inst, a, b);
            Val v = {out, REP_DOUBLE};
            return v;
        }
        char *out = tmp(f);
        const char *pred = op == OP_LT   ? "olt"
                           : op == OP_GT ? "ogt"
                           : op == OP_LE ? "ole"
                                         : "oge";
        emit(f, "%s = fcmp %s double %s, %s", out, pred, a, b);
        char *boxed = tmp(f);
        emit(f, "%s = select i1 %s, i64 %s, i64 %s", boxed, out, u64s(V_TRUE),
             u64s(V_FALSE));
        Val v = {boxed, REP_I64};
        return v;
    }

    if (comparison && lt->k == TY_STRING && rt->k == TY_STRING) {
        const char *name = op == OP_LT   ? "tandem_lt"
                           : op == OP_GT ? "tandem_gt"
                           : op == OP_LE ? "tandem_le"
                                         : "tandem_ge";
        declare(g, name, "i64 (i64, i64, i32, i32)");
        char *out = tmp(f);
        emit(f, "%s = call i64 @%s(i64 %s, i64 %s, i32 %d, i32 %d)", out, name,
             box(f, lv), box(f, rv), line, col);
        Val v = {out, REP_I64};
        return v;
    }

    bool bitwise = op == OP_BAND || op == OP_BOR || op == OP_BXOR ||
                   op == OP_SHL || op == OP_SHR || op == OP_USHR;
    if (bitwise) {
        const char *name = op == OP_BAND   ? "tandem_band"
                           : op == OP_BOR  ? "tandem_bor"
                           : op == OP_BXOR ? "tandem_bxor"
                           : op == OP_SHL  ? "tandem_shl"
                           : op == OP_SHR  ? "tandem_shr"
                                           : "tandem_ushr";
        declare(g, name, "i64 (i64, i64)");
        char *out = tmp(f);
        emit(f, "%s = call i64 @%s(i64 %s, i64 %s)", out, name, box(f, lv),
             box(f, rv));
        Val v = {out, REP_I64};
        return v;
    }

    if (op == OP_IN) {
        declare(g, "tandem_in", "i64 (i64, i64, i32, i32)");
        char *out = tmp(f);
        emit(f, "%s = call i64 @tandem_in(i64 %s, i64 %s, i32 %d, i32 %d)", out,
             box(f, lv), box(f, rv), line, col);
        Val v = {out, REP_I64};
        return v;
    }

    // Unknown operand types: check inline, fall back to the runtime.
    const char *slow = op == OP_ADD   ? "tandem_add"
                       : op == OP_SUB ? "tandem_sub"
                       : op == OP_MUL ? "tandem_mul"
                       : op == OP_DIV ? "tandem_div"
                       : op == OP_MOD ? "tandem_mod"
                       : op == OP_LT  ? "tandem_lt"
                       : op == OP_GT  ? "tandem_gt"
                       : op == OP_LE  ? "tandem_le"
                                      : "tandem_ge";
    declare(g, slow, "i64 (i64, i64, i32, i32)");
    char *a = box(f, lv);
    char *b = box(f, rv);
    char *fast = label(f, "fast");
    char *slow_label = label(f, "slow");
    char *end = label(f, "binend");
    char *a_num = is_number(f, a);
    char *b_num = is_number(f, b);
    char *both = tmp(f);
    emit(f, "%s = and i1 %s, %s", both, a_num, b_num);
    if (arithmetic && op == OP_MOD) {
        // The remainder needs its own blocks: the fast path branches inside,
        // so it cannot be folded into the shared fast/slow pair.
        char *mfast = label(f, "modfast");
        char *mslow = label(f, "modslow");
        char *mend = label(f, "modend");
        cond_br(f, both, mfast, mslow);

        label_line(f, mfast);
        char *ad = tmp(f);
        emit(f, "%s = bitcast i64 %s to double", ad, a);
        char *bd = tmp(f);
        emit(f, "%s = bitcast i64 %s to double", bd, b);
        char *def_label = NULL;
        char *vfast = emit_mod(g, f, ad, bd, &def_label);
        char *fast_boxed = tmp(f);
        emit(f, "%s = bitcast double %s to i64", fast_boxed, vfast);
        br(f, mend);

        // Not a number, or not whole numbers: the runtime handles both.
        label_line(f, mslow);
        char *slow_boxed = tmp(f);
        emit(f, "%s = call i64 @%s(i64 %s, i64 %s, i32 %d, i32 %d)", slow_boxed, slow,
             a, b, line, col);
        br(f, mend);

        label_line(f, mend);
        char *phi = tmp(f);
        emit(f, "%s = phi i64 [ %s, %%%s ], [ %s, %%%s ]", phi, fast_boxed, def_label,
             slow_boxed, mslow);
        Val v = {phi, REP_I64};
        return v;
    }
    cond_br(f, both, fast, slow_label);

    label_line(f, fast);
    char *ad = tmp(f);
    emit(f, "%s = bitcast i64 %s to double", ad, a);
    char *bd = tmp(f);
    emit(f, "%s = bitcast i64 %s to double", bd, b);
    char *fast_boxed;
    if (arithmetic) {
        const char *inst = op == OP_ADD   ? "fadd"
                           : op == OP_SUB ? "fsub"
                           : op == OP_MUL ? "fmul"
                                          : "fdiv";
        char *out = tmp(f);
        emit(f, "%s = %s double %s, %s", out, inst, ad, bd);
        fast_boxed = tmp(f);
        emit(f, "%s = bitcast double %s to i64", fast_boxed, out);
    } else {
        const char *pred = op == OP_LT   ? "olt"
                           : op == OP_GT ? "ogt"
                           : op == OP_LE ? "ole"
                                         : "oge";
        char *cmp = tmp(f);
        emit(f, "%s = fcmp %s double %s, %s", cmp, pred, ad, bd);
        fast_boxed = tmp(f);
        emit(f, "%s = select i1 %s, i64 %s, i64 %s", fast_boxed, cmp, u64s(V_TRUE),
             u64s(V_FALSE));
    }
    br(f, end);

    label_line(f, slow_label);
    char *slow_val = tmp(f);
    emit(f, "%s = call i64 @%s(i64 %s, i64 %s, i32 %d, i32 %d)", slow_val, slow, a, b,
         line, col);
    br(f, end);

    label_line(f, end);
    char *phi = tmp(f);
    emit(f, "%s = phi i64 [ %s, %%%s ], [ %s, %%%s ]", phi, fast_boxed, fast, slow_val,
         slow_label);
    Val v = {phi, REP_I64};
    return v;
}

// ---- conditions ----------------------------------------------------------

static char *to_cond(IRGen *g, FnEmitter *f, Node *e, Val v) {
    Ty *t = e->t ? e->t : T_unknown;
    switch (t->k) {
        case TY_BOOLEAN: {
            char *out = tmp(f);
            emit(f, "%s = icmp eq i64 %s, %s", out, box(f, v), u64s(V_TRUE));
            return out;
        }
        case TY_NUMBER: {
            if (v.rep == REP_INT) {
                char *out = tmp(f);
                emit(f, "%s = icmp ne i64 %s, 0", out, v.reg);
                return out;
            }
            char *d = unbox(g, f, v, t, e->line, e->col);
            char *out = tmp(f);
            emit(f, "%s = fcmp une double %s, %s", out, d, double_lit(0));
            return out;
        }
        case TY_STRING: {
            declare(g, "tandem_truthy", "i1 (i64)");
            char *out = tmp(f);
            emit(f, "%s = call i1 @tandem_truthy(i64 %s)", out, box(f, v));
            return out;
        }
        case TY_ARRAY:
        case TY_COROUTINE:
        case TY_PROMISE:
        case TY_FN:
        case TY_OBJECT:
        case TY_CLASS:
        case TY_INTERFACE:
            return arena_strdup("true");
        default: {
            // The immediate kinds -- booleans, null, undefined and the host
            // objects -- are decided by the value's own bits, so the common
            // `if (map.has(k))`, whose result type is not known here, does not
            // make the call. A number is falsy at zero and at NaN and a string
            // is falsy when empty, rules this emitter must not restate, so both
            // of those still go to the runtime, which is the only place they
            // are written down.
            char *b = box(f, v);
            char *hi = tmp(f);
            emit(f, "%s = lshr i64 %s, 48", hi, b);
            char *isimm = tmp(f);
            emit(f, "%s = icmp eq i64 %s, %d", isimm, hi, 0x7FF9);
            char *imm = label(f, "truthimm");
            char *slow = label(f, "truthslow");
            char *done = label(f, "truthdone");
            cond_br(f, isimm, imm, slow);

            label_line(f, imm);
            char *code = tmp(f);
            emit(f, "%s = and i64 %s, 281474976710655", code, b);
            char *istrue = tmp(f);
            emit(f, "%s = icmp eq i64 %s, 1", istrue, code);
            char *ishost = tmp(f);
            emit(f, "%s = icmp uge i64 %s, 16", ishost, code);
            char *immv = tmp(f);
            emit(f, "%s = or i1 %s, %s", immv, istrue, ishost);
            br(f, done);

            label_line(f, slow);
            declare(g, "tandem_truthy", "i1 (i64)");
            char *rv = tmp(f);
            emit(f, "%s = call i1 @tandem_truthy(i64 %s)", rv, b);
            br(f, done);

            label_line(f, done);
            char *out = tmp(f);
            emit(f, "%s = phi i1 [ %s, %%%s ], [ %s, %%%s ]", out, immv, imm, rv,
                 slow);
            return out;
        }
    }
}

static char *emit_cond(IRGen *g, FnEmitter *f, Node *e) {
    Val v = emit_expr(g, f, e);
    return to_cond(g, f, e, v);
}

// ---- expressions ---------------------------------------------------------

static Val emit_expr_inner(IRGen *g, FnEmitter *f, Node *e) {
    switch (e->kind) {
        case N_NUM: {
            Val v = {double_lit(e->as.num.value), REP_DOUBLE};
            return v;
        }
        case N_STR: {
            Val v = {string_value(g, f, e->as.str.value, e->as.str.len), REP_I64};
            return v;
        }
        case N_REGEX: {
            char *pat = string_value(g, f, e->as.regex.pattern,
                                     strlen(e->as.regex.pattern));
            char *flg = string_value(g, f, e->as.regex.flags,
                                     strlen(e->as.regex.flags));
            declare(g, "tandem_regex_new", "i64 (i64, i64, i32, i32)");
            char *v = tmp(f);
            emit(f, "%s = call i64 @tandem_regex_new(i64 %s, i64 %s, i32 %d, i32 %d)",
                 v, pat, flg, e->line, e->col);
            Val out = {v, REP_I64};
            return out;
        }
        case N_TEMPLATE: {
            // Concatenate the chunks, converting every interpolation with the
            // same String() semantics a value would get from `"" + v`.
            NodeVec *parts = &e->as.templateLit.parts;
            Val acc = {NULL, REP_I64};
            for (int i = 0; i < parts->len; i++) {
                Node *part = parts->data[i];
                Val pv;
                if (part->kind == N_STR) {
                    pv.reg = string_value(g, f, part->as.str.value, part->as.str.len);
                    pv.rep = REP_I64;
                } else {
                    Val raw = emit_expr(g, f, part);
                    declare(g, "tandem_str_from_value", "i64 (i64)");
                    char *out = tmp(f);
                    emit(f, "%s = call i64 @tandem_str_from_value(i64 %s)", out,
                         box(f, raw));
                    pv.reg = out;
                    pv.rep = REP_I64;
                }
                if (!acc.reg) {
                    acc = pv;
                } else {
                    declare(g, "tandem_str_concat", "i64 (i64, i64)");
                    char *out = tmp(f);
                    emit(f, "%s = call i64 @tandem_str_concat(i64 %s, i64 %s)", out,
                         acc.reg, pv.reg);
                    acc.reg = out;
                }
            }
            return acc;
        }
        case N_OBJECT: {
            declare(g, "tandem_objmap_new", "i64 ()");
            char *obj = tmp(f);
            emit(f, "%s = call i64 @tandem_objmap_new()", obj);
            declare(g, "tandem_objmap_set", "void (i64, ptr, i64)");
            declare(g, "tandem_objmap_spread", "void (i64, i64, i32, i32)");
            for (int i = 0; i < e->as.objectLit.values.len; i++) {
                Val v = emit_expr(g, f, e->as.objectLit.values.data[i]);
                char *key = e->as.objectLit.keys.data[i];
                if (!key) {
                    emit(f, "call void @tandem_objmap_spread(i64 %s, i64 %s, i32 %d, i32 %d)",
                         obj, box(f, v), e->line, e->col);
                } else {
                    emit(f, "call void @tandem_objmap_set(i64 %s, ptr @%s, i64 %s)", obj,
                         msg_const(g, key), box(f, v));
                }
            }
            Val out = {obj, REP_I64};
            return out;
        }
        case N_BOOL: {
            Val v = {u64s(e->as.boolean.value ? V_TRUE : V_FALSE), REP_I64};
            return v;
        }
        case N_NULL: {
            Val v = {u64s(V_NULL), REP_I64};
            return v;
        }
        case N_UNDEF: {
            Val v = {u64s(V_UNDEF), REP_I64};
            return v;
        }
        case N_NAME: {
            Sym *sym = e->as.name.sym;
            if (sym->kind == SYM_MODULE) {
                Val out = {call_ns(g, f, sym->module), REP_I64};
                return out;
            }
            if (sym->kind == SYM_BUILTIN) {
                declare(g, "tandem_builtin", "i64 (i32)");
                char *v = tmp(f);
                emit(f, "%s = call i64 @tandem_builtin(i32 %d)", v, sym->builtinId);
                Val out = {v, REP_I64};
                return out;
            }
            if (sym->kind == SYM_HOST) {
                if (strcmp(sym->hostName, "argv") == 0 ||
                    strcmp(sym->hostName, "Map") == 0 ||
                    strcmp(sym->hostName, "Set") == 0 ||
                    strcmp(sym->hostName, "URLSearchParams") == 0) {
                    // These are real runtime values in globals, not immediates:
                    // argv is filled in by main, Map, Set and URLSearchParams
                    // are classes made at start-up.
                    const char *global =
                        strcmp(sym->hostName, "argv") == 0 ? "@tandem_argv_value"
                        : strcmp(sym->hostName, "Map") == 0 ? "@tandem_Map_class"
                        : strcmp(sym->hostName, "Set") == 0 ? "@tandem_Set_class"
                                                           : "@tandem_Params_class";
                    add_external_global_once(g, global);
                    char *v = tmp(f);
                    emit(f, "%s = load i64, ptr %s, align 8", v, global);
                    Val out = {v, REP_I64};
                    return out;
                }
                const HostInfo *h = host_info(sym->hostName);
                Val out = {u64s(TAG_IMM | (uint64_t)(h ? h->id : 0)), REP_I64};
                return out;
            }
            return read_sym(g, f, sym);
        }
        case N_FN:
            return make_closure(g, f, e->as.fnExpr.fn);
        case N_ARRAY:
            return emit_array(g, f, e);
        case N_IMPORT_EXPR: {
            if (e->as.importExpr.target) {
                char *ns = call_ns(g, f, e->as.importExpr.target);
                declare(g, "tandem_promise_resolved", "i64 (i64)");
                char *p = tmp(f);
                emit(f, "%s = call i64 @tandem_promise_resolved(i64 %s)", p, ns);
                Val out = {p, REP_I64};
                return out;
            }
            Val spec = emit_expr(g, f, e->as.importExpr.spec);
            declare(g, "tandem_str_from_value", "i64 (i64)");
            char *spec_str = tmp(f);
            emit(f, "%s = call i64 @tandem_str_from_value(i64 %s)", spec_str,
                 box(f, spec));
            declare(g, "tandem_dynamic_import", "i64 (i64, ptr, ptr, ptr, i32)");
            char *from_dir = module_dir(e->mod->path);
            char *p = tmp(f);
            emit(f,
                 "%s = call i64 @tandem_dynamic_import(i64 %s, ptr @%s, ptr @tandem_modulepaths, ptr @tandem_nsfns, i32 %d)",
                 p, spec_str, msg_const(g, from_dir), e->mod->prog->modules.len);
            Val out = {p, REP_I64};
            return out;
        }
        case N_CALL: {
            Val v = emit_call(g, f, e);
            if (!f->quiet_body) emit_exception_check(g, f);
            return v;
        }
        case N_MEMBER:
            return emit_member(g, f, e);
        case N_INDEX: {
            if (!e->as.index.optional) {
                Node *base = NULL, *row = NULL, *col = NULL;
                if (nested_index_shape(e, &base, &row, &col))
                    return emit_nested_array_read(g, f, e);
            }
            Val obj_val = emit_expr(g, f, e->as.index.object);
            if (e->as.index.optional) emit_chain_check(f, box(f, obj_val));
            Ty *obj_ty = e->as.index.object->t ? e->as.index.object->t : T_unknown;
            Ty *idx_ty = e->as.index.index->t ? e->as.index.index->t : T_unknown;
            if (obj_ty->k == TY_STRING && idx_ty->k == TY_NUMBER) {
                Val idx_val = emit_expr(g, f, e->as.index.index);
                char *idx = unbox(g, f, idx_val, idx_ty, e->line, e->col);
                declare(g, "tandem_str_char", "i64 (i64, double)");
                char *v = tmp(f);
                emit(f, "%s = call i64 @tandem_str_char(i64 %s, double %s)", v,
                     box(f, obj_val), idx);
                Val out = {v, REP_I64};
                return out;
            }
            if ((obj_ty->k == TY_ARRAY || obj_ty->k == TY_TUPLE) &&
                idx_ty->k == TY_NUMBER)
                return emit_array_read(g, f, box(f, obj_val), e);
            char *obj = box(f, obj_val);
            Val idx_val = emit_expr(g, f, e->as.index.index);
            char *idx = box(f, idx_val);
            declare(g, "tandem_index_get", "i64 (i64, i64, i32, i32)");
            char *v = tmp(f);
            emit(f, "%s = call i64 @tandem_index_get(i64 %s, i64 %s, i32 %d, i32 %d)", v,
                 obj, idx, e->line, e->col);
            Val out = {v, REP_I64};
            return out;
        }
        case N_UNARY:
            return emit_unary(g, f, e);
        case N_POSTFIX:
            return emit_update(g, f, e->as.postfix.arg, e->as.postfix.op, true, e->line,
                               e->col);
        case N_BINARY:
            return emit_binary(g, f, e->as.binary.op, e->as.binary.left,
                               e->as.binary.right, e->line, e->col);
        case N_LOGICAL:
            return emit_logical(g, f, e);
        case N_AS: {
            Val inner = emit_expr(g, f, e->as.asExpr.expr);
            Ty *want = e->as.asExpr.ann ? ann_to_ty(e->as.asExpr.ann) : T_unknown;
            if (want->k == TY_NUMBER)
                return (Val){unbox(g, f, inner, T_f64, e->line, e->col),
                             REP_DOUBLE};
            if (want->k == TY_STRING || want->k == TY_BOOLEAN) {
                Val out = {box(f, inner), REP_I64};
                return out;
            }
            return inner;
        }
        case N_OPT_CHAIN:
            return emit_opt_chain(g, f, e);
        case N_TERNARY:
            return emit_ternary(g, f, e);
        case N_ASSIGN: {
            // The analyser has already rewritten compound assignments so that
            // `value` is `target op value`.
            if (is_self_append(e)) {
                Sym *sym = e->as.assign.target->as.name.sym;
                if (sym && sym->strAppend) {
                    Storage *st = (Storage *)imap_get(&f->storages, sym->id);
                    if (!st) {
                        declare_storage(g, f, sym);
                        st = (Storage *)imap_get(&f->storages, sym->id);
                    }
                    Node *add = e->as.assign.value->as.binary.right;
                    size_t litlen = 0;
                    if (st->kind == ST_ALLOCA && inline_append_bytes(add, &litlen)) {
                        Val out = {emit_inline_literal_append(g, f, st, add, litlen),
                                   REP_I64};
                        return out;
                    }
                    Val rhs = emit_expr(g, f, add);
                    declare(g, "tandem_str_append", "i64 (ptr, i64)");
                    char *v = tmp(f);
                    emit(f, "%s = call i64 @tandem_str_append(ptr %s, i64 %s)", v,
                         st->ptr, box(f, rhs));
                    Val out = {v, REP_I64};
                    return out;
                }
            }
            Val value = emit_expr(g, f, e->as.assign.value);
            emit_store(g, f, e->as.assign.target, value, e->line, e->col);
            return value;
        }
        case N_AWAIT: {
            Val arg = emit_expr(g, f, e->as.awaitExpr.arg);
            declare(g, "tandem_await", "i64 (i64, i32, i32)");
            char *v = tmp(f);
            emit(f, "%s = call i64 @tandem_await(i64 %s, i32 %d, i32 %d)", v,
                 box(f, arg), e->line, e->col);
            // A rejected promise resumes the coroutine as an exception.
            emit_exception_check(g, f);
            Val out = {v, REP_I64};
            return out;
        }
        case N_YIELD: {
            if (e->as.yieldExpr.delegate) {
                Val inner = emit_expr(g, f, e->as.yieldExpr.arg);
                declare(g, "tandem_yield_star", "i64 (i64, i32, i32)");
                char *v = tmp(f);
                emit(f, "%s = call i64 @tandem_yield_star(i64 %s, i32 %d, i32 %d)", v,
                     box(f, inner), e->line, e->col);
                Val out = {v, REP_I64};
                return out;
            }
            char *value = u64s(V_UNDEF);
            if (e->as.yieldExpr.arg) {
                Val arg = emit_expr(g, f, e->as.yieldExpr.arg);
                value = box(f, arg);
            }
            declare(g, "tandem_yield", "i64 (i64)");
            char *v = tmp(f);
            emit(f, "%s = call i64 @tandem_yield(i64 %s)", v, value);
            Val out = {v, REP_I64};
            return out;
        }
        case N_CHECK: {
            Val inner = emit_expr(g, f, e->as.check.expr);
            char *checked = emit_check(g, f, e, box(f, inner));
            Val out = {checked, REP_I64};
            return out;
        }
        case N_SPREAD:
            return emit_expr(g, f, e->as.spread.arg);
        case N_PAT_ITER: {
            Val src = emit_expr(g, f, e->as.patIter.source);
            declare(g, "tandem_iter_begin", "i64 (i64, i32, i32)");
            char *it = tmp(f);
            emit(f, "%s = call i64 @tandem_iter_begin(i64 %s, i32 %d, i32 %d)", it,
                 box(f, src), e->line, e->col);
            Val v = {it, REP_I64};
            return v;
        }
        case N_PAT_SLOT: {
            Val it = emit_expr(g, f, e->as.patSlot.iter);
            declare(g, "tandem_iter_slot", "i64 (i64)");
            char *out = tmp(f);
            emit(f, "%s = call i64 @tandem_iter_slot(i64 %s)", out, box(f, it));
            Val v = {out, REP_I64};
            return v;
        }
        case N_REST: {
            Val src = emit_expr(g, f, e->as.rest.source);
            if (!e->as.rest.object) {
                // A rest over a pattern's iterator is whatever the iterator has
                // left; over an array it is the tail after the slots.
                const char *fn = e->as.rest.iter ? "tandem_spread" : "tandem_array_rest";
                declare(g, fn, e->as.rest.iter ? "i64 (i64, i32, i32)" : "i64 (i64, i32)");
                char *out = tmp(f);
                if (e->as.rest.iter)
                    emit(f, "%s = call i64 @%s(i64 %s, i32 %d, i32 %d)", out, fn,
                         box(f, src), e->line, e->col);
                else
                    emit(f, "%s = call i64 @%s(i64 %s, i32 %d)", out, fn, box(f, src),
                         e->as.rest.from);
                Val v = {out, REP_I64};
                return v;
            }
            declare(g, "tandem_objmap_new", "i64 ()");
            declare(g, "tandem_objmap_spread", "void (i64, i64, i32, i32)");
            declare(g, "tandem_objmap_delete", "i1 (i64, ptr)");
            char *obj = tmp(f);
            emit(f, "%s = call i64 @tandem_objmap_new()", obj);
            emit(f, "call void @tandem_objmap_spread(i64 %s, i64 %s, i32 %d, i32 %d)",
                 obj, box(f, src), e->line, e->col);
            for (int i = 0; i < e->as.rest.keys.len; i++)
                emit(f, "call i1 @tandem_objmap_delete(i64 %s, ptr @%s)", obj,
                     msg_const(g, e->as.rest.keys.data[i]));
            Val v = {obj, REP_I64};
            return v;
        }
        case N_BORROW:
            // Compile-time only: the value is passed as-is.
            return emit_expr(g, f, e->as.borrow.expr);
        case N_THIS: {
            Val out = {arena_strdup("%self"), REP_I64};
            return out;
        }
        case N_NEW: {
            bool has_spread = false;
            for (int i = 0; i < e->as.newExpr.args.len; i++) {
                if (e->as.newExpr.args.data[i]->kind == N_SPREAD) has_spread = true;
            }
            if (e->as.newExpr.builtinId && !has_spread &&
                e->as.newExpr.args.len <= 6)
                return emit_builtin_call(g, f, e, e->as.newExpr.builtinId,
                                         &e->as.newExpr.args);
            // A class built on a native one (a subclass of `Error`) has its
            // constructor chain end in C, so the runtime takes the constructor
            // path: it makes the instance, runs the root's field initialisers
            // and calls the constructor there is.
            if (e->as.newExpr.cls && !e->as.newExpr.dynamic && !has_spread &&
                !class_chain_has_native(e->as.newExpr.cls)) {
                ClassDecl *cls = e->as.newExpr.cls;
                Val cv = read_sym(g, f, cls->sym);
                char *c = box(f, cv);
                declare(g, "tandem_inst_new", "i64 (i64)");
                char *inst = tmp(f);
                emit(f, "%s = call i64 @tandem_inst_new(i64 %s)", inst, c);
                // The root class's field initialisers run first; each `super()`
                // then runs one more level's (see N_SUPER_CALL).
                ClassDecl *root = cls;
                while (root->parent) root = root->parent;
                char *r = tmp(f);
                emit(f, "%s = call i64 @t_fn_%d(i64 %s, i32 0, %s)", r,
                     root->fieldInitFn->info->id, inst, undef6());
                emit_direct_call(g, f, cls->ctorFn, inst, &e->as.newExpr.args, true);
                emit_exception_check(g, f);
                Val out = {inst, REP_I64};
                return out;
            }
            char *callee;
            if (e->as.newExpr.cls) {
                Val cv = read_sym(g, f, e->as.newExpr.cls->sym);
                callee = box(f, cv);
            } else {
                Val cv = emit_expr(g, f, e->as.newExpr.callee);
                callee = box(f, cv);
            }
            Argv argv = emit_argv(g, f, &e->as.newExpr.args);
            declare(g, "tandem_new", "i64 (i64, i32, ptr, i32, i32)");
            char *v = tmp(f);
            // The construction site, which an `Error` records as its stack.
            emit_call_here(f, e->line, e->col);
            emit(f, "%s = call i64 @tandem_new(i64 %s, i32 %s, ptr %s, i32 %d, i32 %d)", v,
                 callee, argv.argc, argv.ptr, e->line, e->col);
            emit_exception_check(g, f);
            Val out = {v, REP_I64};
            return out;
        }
        case N_SUPER_CALL: {
            ClassDecl *cls = e->as.superCall.cls;
            bool has_spread = false;
            for (int i = 0; i < e->as.superCall.args.len; i++) {
                if (e->as.superCall.args.data[i]->kind == N_SPREAD) has_spread = true;
            }
            // A native parent's constructor is a C function with no `t_fn_N`,
            // so the runtime runs it and this class's field initialisers.
            if (has_spread || (cls->parent && cls->parent->isNative)) {
                Val pv = read_sym(g, f, cls->parent->sym);
                Val cv = read_sym(g, f, cls->sym);
                Argv argv = emit_argv(g, f, &e->as.superCall.args);
                declare(g, "tandem_super_call",
                        "void (i64, i64, i64, i32, ptr, i32, i32)");
                emit(f,
                     "call void @tandem_super_call(i64 %%self, i64 %s, i64 %s, i32 %s, ptr %s, i32 %d, i32 %d)",
                     box(f, pv), box(f, cv), argv.argc, argv.ptr, e->line, e->col);
                emit_exception_check(g, f);
                Val out = {u64s(V_UNDEF), REP_I64};
                return out;
            }
            emit_direct_call(g, f, e->as.superCall.target, "%self",
                             &e->as.superCall.args, true);
            emit_exception_check(g, f);
            // The parent constructor has run: this class's fields follow.
            char *r = tmp(f);
            emit(f, "%s = call i64 @t_fn_%d(i64 %%self, i32 0, %s)", r,
                 cls->fieldInitFn->info->id, undef6());
            Val out = {u64s(V_UNDEF), REP_I64};
            return out;
        }
        case N_INSTANCEOF: {
            Val v = emit_expr(g, f, e->as.instanceOf.value);
            Val c = emit_expr(g, f, e->as.instanceOf.clsExpr);
            declare(g, "tandem_instanceof", "i1 (i64, i64)");
            char *r = tmp(f);
            emit(f, "%s = call i1 @tandem_instanceof(i64 %s, i64 %s)", r, box(f, v),
                 box(f, c));
            char *out = tmp(f);
            emit(f, "%s = select i1 %s, i64 %s, i64 %s", out, r, u64s(V_TRUE),
                 u64s(V_FALSE));
            Val res = {out, REP_I64};
            return res;
        }
        default: {
            Val out = {u64s(V_UNDEF), REP_I64};
            return out;
        }
    }
}

static Val emit_expr(IRGen *g, FnEmitter *f, Node *e) {
    DEPTH_GUARD(e->line, e->col);
    Val v = emit_expr_inner(g, f, e);
    DEPTH_LEAVE();
    return v;
}

// ---- module --------------------------------------------------------------

static FnNode *init_function(Module *m) {
    FnNode *fn = (FnNode *)arena_alloc(sizeof(FnNode));
    memset(fn, 0, sizeof *fn);
    fn->name = arena_strdup("tandem_init");
    fn->line = 1;
    fn->col = 1;
    fn->mod = m;
    Node *body = (Node *)arena_alloc(sizeof(Node));
    memset(body, 0, sizeof *body);
    body->kind = N_BLOCK;
    body->line = 1;
    body->col = 1;
    body->mod = m;
    body->as.block.items = m->body;
    fn->body = body;
    FnInfo *info = (FnInfo *)arena_alloc(sizeof(FnInfo));
    memset(info, 0, sizeof *info);
    info->retTy = T_unknown;
    fn->info = info;
    return fn;
}

// The namespace-object constructor for a module. It is written directly in
// IR rather than as an AST because it has no source: load the cache, build the
// object once, fill it with the module's exports, return it.
static void emit_ns_function(IRGen *g, Module *m) {
    FnNode *fn = (FnNode *)arena_alloc(sizeof(FnNode));
    memset(fn, 0, sizeof *fn);
    fn->name = str_fmt("tandem_ns_%d", m->id);
    fn->line = 1;
    fn->col = 1;
    fn->mod = m;
    FnInfo *info = (FnInfo *)arena_alloc(sizeof(FnInfo));
    memset(info, 0, sizeof *info);
    info->retTy = T_object;
    fn->info = info;

    FnEmitter *f = (FnEmitter *)arena_alloc(sizeof(FnEmitter));
    memset(f, 0, sizeof *f);
    buf_init(&f->lines);
    buf_init(&f->allocas);
    f->fn = fn;
    f->name = str_fmt("t_modns_%d", m->id);
    f->current = arena_strdup("entry");
    f->entryBlock = arena_strdup("entry");
    if (g->nfns == g->capFns) {
        g->capFns = g->capFns ? g->capFns * 2 : 32;
        g->fns = (FnEmitter **)realloc(g->fns, (size_t)g->capFns * sizeof(FnEmitter *));
    }
    g->fns[g->nfns++] = f;

    add_global(g, str_fmt("@ns_%d", m->id), "i64", "global", "0");
    char *cached = tmp(f);
    emit(f, "%s = load i64, ptr @ns_%d, align 8", cached, m->id);
    char *is_null = tmp(f);
    emit(f, "%s = icmp eq i64 %s, 0", is_null, cached);
    char *build = label(f, "nsbuild");
    char *done = label(f, "nsdone");
    cond_br(f, is_null, build, done);
    label_line(f, build);
    declare(g, "tandem_objmap_new", "i64 ()");
    char *obj = tmp(f);
    emit(f, "%s = call i64 @tandem_objmap_new()", obj);
    emit(f, "store i64 %s, ptr @ns_%d, align 8", obj, m->id);
    declare(g, "tandem_objmap_set", "void (i64, ptr, i64)");
    for (int i = 0; i < m->nsExports.len; i++) {
        ExportEntry *entry = &m->nsExports.data[i];
        char *value;
        if (entry->sym->kind == SYM_MODULE) {
            value = call_ns(g, f, entry->sym->module);
        } else {
            value = box(f, read_sym(g, f, entry->sym));
        }
        emit(f, "call void @tandem_objmap_set(i64 %s, ptr @%s, i64 %s)", obj,
             msg_const(g, entry->name), value);
    }
    ret(f, obj);
    label_line(f, done);
    ret(f, cached);
}

// One wrapper per export, under the stable name the loader looks up. The body
// is the call the library would make itself: same argument slots, same boxed
// convention, so a wrapper adds one call and changes no answer. `self` is the
// caller's (the loader passes undefined) and ignored: an exported function
// reads its module's variables through its own closure, so the wrapper builds
// that closure here rather than trusting a receiver that came across the
// boundary.
static void emit_export_wrapper(IRGen *g, DynExport *e) {
    FnNode *target = dyn_export_fn(e);
    if (dyn_export_is_fn(e)) {
        if (!target) return;
        if (!target->info->emitted) {
            target->info->emitted = true;
            emit_function(g, target, str_fmt("t_fn_%d", target->info->id));
        }
    }
    FnNode *fn = (FnNode *)arena_alloc(sizeof(FnNode));
    memset(fn, 0, sizeof *fn);
    fn->name = str_fmt("tdm_export_%s", dyn_export_name(e));
    fn->line = target ? target->line : 0;
    fn->col = target ? target->col : 0;
    fn->mod = target ? target->mod : NULL;
    FnInfo *info = (FnInfo *)arena_alloc(sizeof(FnInfo));
    memset(info, 0, sizeof *info);
    info->retTy = T_unknown;
    fn->info = info;

    FnEmitter *f = (FnEmitter *)arena_alloc(sizeof(FnEmitter));
    memset(f, 0, sizeof *f);
    buf_init(&f->lines);
    buf_init(&f->allocas);
    f->fn = fn;
    f->name = fn->name;
    f->current = arena_strdup("entry");
    f->entryBlock = arena_strdup("entry");
    if (g->nfns == g->capFns) {
        g->capFns = g->capFns ? g->capFns * 2 : 32;
        g->fns = (FnEmitter **)realloc(g->fns, (size_t)g->capFns * sizeof(FnEmitter *));
    }
    g->fns[g->nfns++] = f;

    // A constant's wrapper ignores its arguments and answers the value the
    // library's module slot holds; a function's forwards all six, behind a
    // closure built over the library's own module cell.
    if (dyn_export_is_fn(e)) {
        Val self = make_closure(g, f, target);
        char *r = tmp(f);
        emit(f, "%s = call i64 @t_fn_%d(i64 %s, i32 %%argc, i64 %%a0, i64 %%a1, "
                "i64 %%a2, i64 %%a3, i64 %%a4, i64 %%a5)",
             r, target->info->id, self.reg);
        ret(f, r);
    } else {
        declare_storage(g, f, dyn_export_sym(e));
        Val v = read_sym(g, f, dyn_export_sym(e));
        ret(f, box(f, v));
    }
}

// What a shared build makes visible: the manifest, the loader's entry point,
// and the wrappers. Everything else the module emits is hidden.
static void emit_cabi_surface(IRGen *g, Buf *out);
static void emit_shared_surface(IRGen *g, Buf *out) {
    if (g->cabi) {
        emit_cabi_surface(g, out);
        return;
    }
    Buf man;
    buf_init(&man);
    dyn_surface_manifest(g->surface, &man);
    buf_printf(out, "@tdm_manifest = global [%zu x i8] c\"", man.len + 1);
    escape_bytes(out, man.data ? man.data : "", man.len);
    buf_str(out, "\\00\"\n\n");
    free(man.data);

    // The module's own initialiser, run once, on the first load. The flag is
    // what makes a second `dyn.open` of the same library a no-op rather than a
    // second round of top-level statements.
    buf_str(out, "@tdm_loaded = hidden global i64 0\n\n");
    buf_str(out, "define i64 @tdm_lib_load() {\nentry:\n");
    buf_str(out, "  %was = load i64, ptr @tdm_loaded, align 8\n");
    buf_str(out, "  %seen = icmp ne i64 %was, 0\n");
    buf_str(out, "  br i1 %seen, label %done, label %run\n");
    buf_str(out, "run:\n");
    buf_str(out, "  store i64 1, ptr @tdm_loaded, align 8\n");
    buf_printf(out, "  %%e = call i64 @tandem_entry(i64 %s, i32 0, i64 %s, i64 %s, "
                    "i64 %s, i64 %s, i64 %s, i64 %s)\n",
               u64s(V_UNDEF), u64s(V_UNDEF), u64s(V_UNDEF), u64s(V_UNDEF),
               u64s(V_UNDEF), u64s(V_UNDEF), u64s(V_UNDEF));
    buf_str(out, "  br label %done\ndone:\n  ret i64 0\n}\n\n");
}


// ---- the C-ABI export surface (docs/c-abi-modules.md) --------------------

static const char *cabi_llvm_type(CAbiKind k) {
    switch (k) {
        case CABIK_VOID: return "void";
        case CABIK_BOOL: return "i1";
        case CABIK_I8: case CABIK_U8: return "i8";
        case CABIK_I16: case CABIK_U16: return "i16";
        case CABIK_I32: case CABIK_U32: case CABIK_CHAR: return "i32";
        case CABIK_I64: case CABIK_U64: return "i64";
        case CABIK_F64: return "double";
        case CABIK_STRING: return "%tdm_str";
        case CABIK_CSTRING: case CABIK_PTR: case CABIK_CALLBACK: return "ptr";
        case CABIK_SLICE: return "%tdm_slice";
    }
    return "i64";
}

static bool cabi_is_unsigned(CAbiKind k) {
    return k == CABIK_U8 || k == CABIK_U16 || k == CABIK_U32 || k == CABIK_U64;
}

static int cabi_kind_width(CAbiKind k) {
    switch (k) {
        case CABIK_I8: case CABIK_U8: return 8;
        case CABIK_I16: case CABIK_U16: return 16;
        case CABIK_I32: case CABIK_U32: case CABIK_CHAR: return 32;
        case CABIK_I64: case CABIK_U64: return 64;
        default: return 0;
    }
}

static FnEmitter *cabi_new_emitter(IRGen *g, const char *name) {
    FnNode *fn = (FnNode *)arena_alloc(sizeof(FnNode));
    memset(fn, 0, sizeof *fn);
    fn->name = arena_strdup(name);
    FnInfo *info = (FnInfo *)arena_alloc(sizeof(FnInfo));
    memset(info, 0, sizeof *info);
    info->retTy = T_unknown;
    fn->info = info;
    FnEmitter *f = (FnEmitter *)arena_alloc(sizeof(FnEmitter));
    memset(f, 0, sizeof *f);
    buf_init(&f->lines);
    buf_init(&f->allocas);
    f->fn = fn;
    f->name = fn->name;
    f->current = arena_strdup("entry");
    f->entryBlock = arena_strdup("entry");
    if (g->nfns == g->capFns) {
        g->capFns = g->capFns ? g->capFns * 2 : 32;
        g->fns = (FnEmitter **)realloc(g->fns, (size_t)g->capFns * sizeof(FnEmitter *));
    }
    g->fns[g->nfns++] = f;
    return f;
}

// One C argument, converted to the Tandem value the module's function expects.
static char *cabi_stub_arg(IRGen *g, FnEmitter *f, const char *arg, CAbiKind k, CAbiKind elem) {
    switch (k) {
        case CABIK_I8: case CABIK_U8: case CABIK_I16: case CABIK_U16:
        case CABIK_I32: case CABIK_U32: case CABIK_I64: case CABIK_U64: {
            const char *ty = cabi_llvm_type(k);
            char *x = (char *)arg;
            if (cabi_kind_width(k) < 64) {
                char *ext = tmp(f);
                emit(f, "%s = %s %s %s to i64", ext, cabi_is_unsigned(k) ? "zext" : "sext", ty,
                     arg);
                x = ext;
            }
            const char *helper = cabi_is_unsigned(k) ? "tandem_cabi_value_from_u64"
                                                      : "tandem_cabi_value_from_i64";
            declare(g, helper, "i64 (i64)");
            char *v = tmp(f);
            emit(f, "%s = call i64 @%s(i64 %s)", v, helper, x);
            return v;
        }
        case CABIK_F64: {
            declare(g, "tandem_cabi_value_from_f64", "i64 (double)");
            char *v = tmp(f);
            emit(f, "%s = call i64 @tandem_cabi_value_from_f64(double %s)", v, arg);
            return v;
        }
        case CABIK_BOOL: {
            declare(g, "tandem_cabi_value_from_bool", "i64 (i32)");
            char *z = tmp(f);
            emit(f, "%s = zext i1 %s to i32", z, arg);
            char *v = tmp(f);
            emit(f, "%s = call i64 @tandem_cabi_value_from_bool(i32 %s)", v, z);
            return v;
        }
        case CABIK_CHAR: {
            declare(g, "tandem_cabi_value_from_char", "i64 (i32)");
            char *v = tmp(f);
            emit(f, "%s = call i64 @tandem_cabi_value_from_char(i32 %s)", v, arg);
            return v;
        }
        case CABIK_STRING: {
            declare(g, "tandem_cabi_str_from_c", "i64 (ptr, i64)");
            char *p = tmp(f);
            emit(f, "%s = extractvalue %%tdm_str %s, 0", p, arg);
            char *l = tmp(f);
            emit(f, "%s = extractvalue %%tdm_str %s, 1", l, arg);
            char *v = tmp(f);
            emit(f, "%s = call i64 @tandem_cabi_str_from_c(ptr %s, i64 %s)", v, p, l);
            return v;
        }
        case CABIK_CSTRING: {
            declare(g, "tandem_ffi_cstring_view", "i64 (ptr)");
            char *v = tmp(f);
            emit(f, "%s = call i64 @tandem_ffi_cstring_view(ptr %s)", v, arg);
            return v;
        }
        case CABIK_PTR: {
            declare(g, "tandem_ffi_ptr_view", "i64 (ptr)");
            char *v = tmp(f);
            emit(f, "%s = call i64 @tandem_ffi_ptr_view(ptr %s)", v, arg);
            return v;
        }
        case CABIK_SLICE: {
            declare(g, "tandem_cabi_slice_to_array", "i64 (ptr, i64, i32)");
            char *p = tmp(f);
            emit(f, "%s = extractvalue %%tdm_slice %s, 0", p, arg);
            char *l = tmp(f);
            emit(f, "%s = extractvalue %%tdm_slice %s, 1", l, arg);
            char *v = tmp(f);
            emit(f, "%s = call i64 @tandem_cabi_slice_to_array(ptr %s, i64 %s, i32 %d)", v, p,
                 l, (int)elem);
            return v;
        }
        default:
            return u64s(V_UNDEF);
    }
}

static void cabi_stub_zero_return(FnEmitter *f, CAbiKind k) {
    switch (k) {
        case CABIK_VOID: emit(f, "ret void"); break;
        case CABIK_BOOL: emit(f, "ret i1 false"); break;
        case CABIK_F64: emit(f, "ret double 0.0"); break;
        case CABIK_STRING: emit(f, "ret %%tdm_str zeroinitializer"); break;
        case CABIK_SLICE: emit(f, "ret %%tdm_slice zeroinitializer"); break;
        case CABIK_CSTRING: case CABIK_PTR: emit(f, "ret ptr null"); break;
        default: emit(f, "ret %s 0", cabi_llvm_type(k)); break;
    }
    f->terminated = true;
}

static void cabi_stub_return(IRGen *g, FnEmitter *f, CAbiKind k, CAbiKind elem,
                             const char *reg) {
    char *r;
    switch (k) {
        case CABIK_VOID:
            emit(f, "ret void");
            break;
        case CABIK_BOOL: {
            declare(g, "tandem_cabi_bool_from_value", "i32 (i64)");
            r = tmp(f);
            emit(f, "%s = call i32 @tandem_cabi_bool_from_value(i64 %s)", r, reg);
            char *t = tmp(f);
            emit(f, "%s = trunc i32 %s to i1", t, r);
            emit(f, "ret i1 %s", t);
            break;
        }
        case CABIK_I8: case CABIK_U8: case CABIK_I16: case CABIK_U16:
        case CABIK_I32: case CABIK_U32: case CABIK_I64: case CABIK_U64: {
            const char *helper = cabi_is_unsigned(k) ? "tandem_cabi_u64_from_value"
                                                      : "tandem_cabi_i64_from_value";
            declare(g, helper, "i64 (i64)");
            r = tmp(f);
            emit(f, "%s = call i64 @%s(i64 %s)", r, helper, reg);
            const char *ty = cabi_llvm_type(k);
            if (cabi_kind_width(k) < 64) {
                char *t = tmp(f);
                emit(f, "%s = trunc i64 %s to %s", t, r, ty);
                r = t;
            }
            emit(f, "ret %s %s", ty, r);
            break;
        }
        case CABIK_F64: {
            declare(g, "tandem_cabi_f64_from_value", "double (i64)");
            r = tmp(f);
            emit(f, "%s = call double @tandem_cabi_f64_from_value(i64 %s)", r, reg);
            emit(f, "ret double %s", r);
            break;
        }
        case CABIK_CHAR: {
            declare(g, "tandem_cabi_char_from_value", "i32 (i64)");
            r = tmp(f);
            emit(f, "%s = call i32 @tandem_cabi_char_from_value(i64 %s)", r, reg);
            emit(f, "ret i32 %s", r);
            break;
        }
        case CABIK_STRING: {
            declare(g, "tandem_cabi_str_to_c", "void (i64, ptr, ptr)");
            char *pp = alloca_(f, "ptr", str_fmt("cabi_p%d", f->n++));
            char *ll = alloca_(f, "i64", str_fmt("cabi_l%d", f->n++));
            emit(f, "call void @tandem_cabi_str_to_c(i64 %s, ptr %s, ptr %s)", reg, pp, ll);
            char *pv = tmp(f);
            emit(f, "%s = load ptr, ptr %s, align 8", pv, pp);
            char *lv = tmp(f);
            emit(f, "%s = load i64, ptr %s, align 8", lv, ll);
            char *a = tmp(f);
            emit(f, "%s = insertvalue %%tdm_str { ptr null, i64 0 }, ptr %s, 0", a, pv);
            char *b = tmp(f);
            emit(f, "%s = insertvalue %%tdm_str %s, i64 %s, 1", b, a, lv);
            emit(f, "ret %%tdm_str %s", b);
            break;
        }
        case CABIK_CSTRING: {
            declare(g, "tandem_cabi_cstring_from_value", "ptr (i64)");
            r = tmp(f);
            emit(f, "%s = call ptr @tandem_cabi_cstring_from_value(i64 %s)", r, reg);
            emit(f, "ret ptr %s", r);
            break;
        }
        case CABIK_PTR: {
            declare(g, "tandem_cabi_ptr_from_value", "ptr (i64)");
            r = tmp(f);
            emit(f, "%s = call ptr @tandem_cabi_ptr_from_value(i64 %s)", r, reg);
            emit(f, "ret ptr %s", r);
            break;
        }
        case CABIK_SLICE: {
            declare(g, "tandem_cabi_array_to_slice", "void (i64, i32, ptr, ptr)");
            char *pp = alloca_(f, "ptr", str_fmt("cabi_p%d", f->n++));
            char *ll = alloca_(f, "i64", str_fmt("cabi_l%d", f->n++));
            emit(f, "call void @tandem_cabi_array_to_slice(i64 %s, i32 %d, ptr %s, ptr %s)",
                 reg, (int)elem, pp, ll);
            char *pv = tmp(f);
            emit(f, "%s = load ptr, ptr %s, align 8", pv, pp);
            char *lv = tmp(f);
            emit(f, "%s = load i64, ptr %s, align 8", lv, ll);
            char *a = tmp(f);
            emit(f, "%s = insertvalue %%tdm_slice { ptr null, i64 0 }, ptr %s, 0", a, pv);
            char *b = tmp(f);
            emit(f, "%s = insertvalue %%tdm_slice %s, i64 %s, 1", b, a, lv);
            emit(f, "ret %%tdm_slice %s", b);
            break;
        }
    }
    f->terminated = true;
}

// The Tandem-ABI trampoline behind one C callback parameter: its closure holds
// the C function pointer in cell 0, and this code converts the Tandem argument
// values to C values, calls the pointer, and boxes the answer. When the pointer
// cell was cleared (the boundary call that received it has returned), it raises
// ECALLBACK instead of calling anything.
static void emit_cabi_callback_trampoline(IRGen *g, CAbiExport *e, int pidx,
                                          CAbiCallSig *cs) {
    char *name = str_fmt("t_fn_cabi_cb_%s_%d", cabi_export_symbol(e), pidx);
    FnEmitter *f = cabi_new_emitter(g, name);
    f->cRetType = "i64";
    f->cParams =
        "i64 %self, i32 %argc, i64 %a0, i64 %a1, i64 %a2, i64 %a3, i64 %a4, i64 %a5";
    declare(g, "tandem_cabi_callback_target", "ptr (i64)");
    char *fp = tmp(f);
    emit(f, "%s = call ptr @tandem_cabi_callback_target(i64 %%self)", fp);
    char *isnull = tmp(f);
    emit(f, "%s = icmp eq ptr %s, null", isnull, fp);
    char *lfail = label(f, "cbfail"), *lgo = label(f, "cbgo");
    cond_br(f, isnull, lfail, lgo);
    label_line(f, lfail);
    declare(g, "tandem_cabi_callback_expired", "void ()");
    emit(f, "call void @tandem_cabi_callback_expired()");
    emit(f, "ret i64 %s", u64s(V_UNDEF));
    label_line(f, lgo);

    char *cargs[6] = {NULL, NULL, NULL, NULL, NULL, NULL};
    for (int i = 0; i < cs->nparams; i++) {
        char *val = str_fmt("%%a%d", i);
        CAbiKind k = cs->params[i];
        switch (k) {
            case CABIK_I8: case CABIK_U8: case CABIK_I16: case CABIK_U16:
            case CABIK_I32: case CABIK_U32: case CABIK_I64: case CABIK_U64: {
                const char *helper = cabi_is_unsigned(k) ? "tandem_cabi_u64_from_value"
                                                          : "tandem_cabi_i64_from_value";
                declare(g, helper, "i64 (i64)");
                char *x = tmp(f);
                emit(f, "%s = call i64 @%s(i64 %s)", x, helper, val);
                const char *ty = cabi_llvm_type(k);
                if (cabi_kind_width(k) < 64) {
                    char *t = tmp(f);
                    emit(f, "%s = trunc i64 %s to %s", t, x, ty);
                    x = t;
                }
                cargs[i] = x;
                break;
            }
            case CABIK_F64: {
                declare(g, "tandem_cabi_f64_from_value", "double (i64)");
                char *x = tmp(f);
                emit(f, "%s = call double @tandem_cabi_f64_from_value(i64 %s)", x, val);
                cargs[i] = x;
                break;
            }
            case CABIK_BOOL: {
                declare(g, "tandem_cabi_bool_from_value", "i32 (i64)");
                char *z = tmp(f);
                emit(f, "%s = call i32 @tandem_cabi_bool_from_value(i64 %s)", z, val);
                char *t = tmp(f);
                emit(f, "%s = trunc i32 %s to i1", t, z);
                cargs[i] = t;
                break;
            }
            case CABIK_CHAR: {
                declare(g, "tandem_cabi_char_from_value", "i32 (i64)");
                char *x = tmp(f);
                emit(f, "%s = call i32 @tandem_cabi_char_from_value(i64 %s)", x, val);
                cargs[i] = x;
                break;
            }
            case CABIK_STRING: {
                declare(g, "tandem_cabi_str_from_value", "void (i64, ptr, ptr)");
                char *pp = alloca_(f, "ptr", str_fmt("cabi_p%d", f->n++));
                char *ll = alloca_(f, "i64", str_fmt("cabi_l%d", f->n++));
                emit(f, "call void @tandem_cabi_str_from_value(i64 %s, ptr %s, ptr %s)", val,
                     pp, ll);
                char *pv = tmp(f);
                emit(f, "%s = load ptr, ptr %s, align 8", pv, pp);
                char *lv = tmp(f);
                emit(f, "%s = load i64, ptr %s, align 8", lv, ll);
                char *a = tmp(f);
                emit(f, "%s = insertvalue %%tdm_str { ptr null, i64 0 }, ptr %s, 0", a, pv);
                char *b = tmp(f);
                emit(f, "%s = insertvalue %%tdm_str %s, i64 %s, 1", b, a, lv);
                cargs[i] = b;
                break;
            }
            case CABIK_CSTRING: {
                declare(g, "tandem_cabi_cstring_from_value", "ptr (i64)");
                char *x = tmp(f);
                emit(f, "%s = call ptr @tandem_cabi_cstring_from_value(i64 %s)", x, val);
                cargs[i] = x;
                break;
            }
            case CABIK_PTR: {
                declare(g, "tandem_cabi_ptr_from_value", "ptr (i64)");
                char *x = tmp(f);
                emit(f, "%s = call ptr @tandem_cabi_ptr_from_value(i64 %s)", x, val);
                cargs[i] = x;
                break;
            }
            default:
                cargs[i] = "null";
                break;
        }
    }
    Buf argstr;
    buf_init(&argstr);
    for (int i = 0; i < cs->nparams; i++) {
        if (i) buf_str(&argstr, ", ");
        buf_printf(&argstr, "%s %s", cabi_llvm_type(cs->params[i]),
                   cargs[i] ? cargs[i] : "null");
    }
    const char *cargs_s = argstr.data ? argstr.data : "";
    if (cs->ret == CABIK_VOID) {
        emit(f, "call void %s(%s)", fp, cargs_s);
        free(argstr.data);
        emit(f, "ret i64 %s", u64s(V_UNDEF));
        f->terminated = true;
        return;
    }
    const char *retty = cabi_llvm_type(cs->ret);
    char *res = tmp(f);
    emit(f, "%s = call %s %s(%s)", res, retty, fp, cargs_s);
    free(argstr.data);
    char *out = NULL;
    switch (cs->ret) {
        case CABIK_I8: case CABIK_U8: case CABIK_I16: case CABIK_U16:
        case CABIK_I32: case CABIK_U32: case CABIK_I64: case CABIK_U64: {
            const char *helper = cabi_is_unsigned(cs->ret) ? "tandem_cabi_value_from_u64"
                                                            : "tandem_cabi_value_from_i64";
            declare(g, helper, "i64 (i64)");
            char *x = res;
            if (cabi_kind_width(cs->ret) < 64) {
                char *e2 = tmp(f);
                emit(f, "%s = %s %s %s to i64", e2,
                     cabi_is_unsigned(cs->ret) ? "zext" : "sext", retty, res);
                x = e2;
            }
            out = tmp(f);
            emit(f, "%s = call i64 @%s(i64 %s)", out, helper, x);
            break;
        }
        case CABIK_F64: {
            declare(g, "tandem_cabi_value_from_f64", "i64 (double)");
            out = tmp(f);
            emit(f, "%s = call i64 @tandem_cabi_value_from_f64(double %s)", out, res);
            break;
        }
        case CABIK_BOOL: {
            declare(g, "tandem_cabi_value_from_bool", "i64 (i32)");
            char *z = tmp(f);
            emit(f, "%s = zext i1 %s to i32", z, res);
            out = tmp(f);
            emit(f, "%s = call i64 @tandem_cabi_value_from_bool(i32 %s)", out, z);
            break;
        }
        case CABIK_CHAR: {
            declare(g, "tandem_cabi_value_from_char", "i64 (i32)");
            out = tmp(f);
            emit(f, "%s = call i64 @tandem_cabi_value_from_char(i32 %s)", out, res);
            break;
        }
        case CABIK_CSTRING: {
            declare(g, "tandem_cabi_value_from_cstring", "i64 (ptr)");
            out = tmp(f);
            emit(f, "%s = call i64 @tandem_cabi_value_from_cstring(ptr %s)", out, res);
            break;
        }
        case CABIK_PTR: {
            declare(g, "tandem_cabi_value_from_ptr", "i64 (ptr)");
            out = tmp(f);
            emit(f, "%s = call i64 @tandem_cabi_value_from_ptr(ptr %s)", out, res);
            break;
        }
        default:
            out = u64s(V_UNDEF);
            break;
    }
    emit(f, "ret i64 %s", out ? out : u64s(V_UNDEF));
    f->terminated = true;
}

// The exported C function for one `export`: converts its C arguments to Tandem
// values, calls the module's own function through its closure, and converts the
// answer back. A Tandem throw becomes the module's last-error and the return
// type's zero value.
static void emit_cabi_export_stub(IRGen *g, CAbiExport *e) {
    FnNode *target = cabi_export_fn(e);
    if (target && !target->info->emitted) {
        target->info->emitted = true;
        emit_function(g, target, str_fmt("t_fn_%d", target->info->id));
    }
    const char *retty = cabi_llvm_type(cabi_export_ret(e));
    Buf params;
    buf_init(&params);
    int np = cabi_export_nparams(e);
    for (int i = 0; i < np; i++) {
        if (i) buf_str(&params, ", ");
        buf_printf(&params, "%s %%a%d", cabi_llvm_type(cabi_export_param(e, i)), i);
    }
    if (!params.data) buf_str(&params, "");
    FnEmitter *f = cabi_new_emitter(g, cabi_export_symbol(e));
    f->cRetType = retty;
    f->cParams = params.data ? params.data : "";

    declare(g, "tandem_cabi_boot", "void ()");
    declare(g, "tandem_cabi_clear_error", "void ()");
    declare(g, "tandem_cabi_record_error", "void ()");
    char *bootname = str_fmt("tdm_%s_boot", cabi_surface_module(g->cabiSurface));
    emit(f, "call void @tandem_cabi_boot()");
    emit(f, "call void @tandem_cabi_clear_error()");
    emit(f, "call void @%s()", bootname);
    char *flag = tmp(f);
    emit(f, "%s = load i32, ptr @tandem_exception_flag, align 4", flag);
    char *pend = tmp(f);
    emit(f, "%s = icmp ne i32 %s, 0", pend, flag);
    char *fail1 = label(f, "cabifail"), *ok1 = label(f, "cabiok");
    cond_br(f, pend, fail1, ok1);
    label_line(f, fail1);
    emit(f, "call void @tandem_cabi_record_error()");
    cabi_stub_zero_return(f, cabi_export_ret(e));
    label_line(f, ok1);

    char *vals[6];
    char *cbvals[6];
    for (int i = 0; i < 6; i++) {
        vals[i] = u64s(V_UNDEF);
        cbvals[i] = NULL;
    }
    for (int i = 0; i < np; i++) {
        char *arg = str_fmt("%%a%d", i);
        CAbiKind pk = cabi_export_param(e, i);
        if (pk == CABIK_CALLBACK) {
            CAbiCallSig *cs = cabi_export_param_cb(e, i);
            emit_cabi_callback_trampoline(g, e, i, cs);
            declare(g, "tandem_cabi_null_callback", "void (ptr)");
            declare(g, "tandem_cabi_callback_new", "i64 (ptr, i32, ptr)");
            char *isnull = tmp(f);
            emit(f, "%s = icmp eq ptr %s, null", isnull, arg);
            char *lnull = label(f, "cabicbnull"), *lok = label(f, "cabicbok");
            cond_br(f, isnull, lnull, lok);
            label_line(f, lnull);
            const char *pname = target && i < target->params.len
                                    ? target->params.data[i]->name
                                    : "callback";
            emit(f, "call void @tandem_cabi_null_callback(ptr @%s)", msg_const(g, pname));
            cabi_stub_zero_return(f, cabi_export_ret(e));
            label_line(f, lok);
            char *cbv = tmp(f);
            emit(f,
                 "%s = call i64 @tandem_cabi_callback_new(ptr @t_fn_cabi_cb_%s_%d, i32 %d, "
                 "ptr %s)",
                 cbv, cabi_export_symbol(e), i, cs->nparams, arg);
            cbvals[i] = cbv;
            vals[i] = cbv;
            continue;
        }
        vals[i] = cabi_stub_arg(g, f, arg, pk, cabi_export_param_elem(e, i));
    }
    Val self = make_closure(g, f, target);
    char *r = tmp(f);
    emit(f,
         "%s = call i64 @t_fn_%d(i64 %s, i32 %d, i64 %s, i64 %s, i64 %s, i64 %s, i64 %s, "
         "i64 %s)",
         r, target->info->id, self.reg, np, vals[0], vals[1], vals[2], vals[3], vals[4],
         vals[5]);
    char *flag2 = tmp(f);
    emit(f, "%s = load i32, ptr @tandem_exception_flag, align 4", flag2);
    char *pend2 = tmp(f);
    emit(f, "%s = icmp ne i32 %s, 0", pend2, flag2);
    char *fail2 = label(f, "cabifail"), *ok2 = label(f, "cabiok");
    cond_br(f, pend2, fail2, ok2);
    label_line(f, fail2);
    if (np > 0) declare(g, "tandem_cabi_callback_release", "void (i64)");
    for (int i = 0; i < np; i++)
        if (cbvals[i]) emit(f, "call void @tandem_cabi_callback_release(i64 %s)", cbvals[i]);
    emit(f, "call void @tandem_cabi_record_error()");
    cabi_stub_zero_return(f, cabi_export_ret(e));
    label_line(f, ok2);
    for (int i = 0; i < np; i++)
        if (cbvals[i]) emit(f, "call void @tandem_cabi_callback_release(i64 %s)", cbvals[i]);
    cabi_stub_return(g, f, cabi_export_ret(e), cabi_export_ret_elem(e), r);
}

static void emit_cabi_surface(IRGen *g, Buf *out) {
    Buf man;
    buf_init(&man);
    cabi_surface_manifest(g->cabiSurface, &man);
    buf_printf(out, "@tdm_manifest = global [%zu x i8] c\"", man.len + 1);
    escape_bytes(out, man.data ? man.data : "", man.len);
    buf_str(out, "\\00\"\n\n");
    free(man.data);

    const char *mod = cabi_surface_module(g->cabiSurface);
    buf_str(out, "\n@tdm_loaded = hidden global i64 0\n\n");
    buf_printf(out,
               "define hidden void @tdm_%s_boot() {\nentry:\n"
               "  call void @tandem_cabi_boot()\n"
               "  %%was = load i64, ptr @tdm_loaded, align 8\n"
               "  %%seen = icmp ne i64 %%was, 0\n"
               "  br i1 %%seen, label %%done, label %%run\n"
               "run:\n"
               "  store i64 1, ptr @tdm_loaded, align 8\n"
               "  %%e = call i64 @tandem_entry(i64 %s, i32 0, i64 %s, i64 %s, i64 %s, "
               "i64 %s, i64 %s, i64 %s)\n"
               "  br label %%done\n"
               "done:\n"
               "  ret void\n}\n\n",
               mod, u64s(V_UNDEF), u64s(V_UNDEF), u64s(V_UNDEF), u64s(V_UNDEF),
               u64s(V_UNDEF), u64s(V_UNDEF), u64s(V_UNDEF));
    buf_printf(out,
               "define i32 @tdm_%s_init() {\nentry:\n"
               "  call void @tandem_cabi_clear_error()\n"
               "  call void @tdm_%s_boot()\n"
               "  %%flag = load i32, ptr @tandem_exception_flag, align 4\n"
               "  %%pend = icmp ne i32 %%flag, 0\n"
               "  br i1 %%pend, label %%fail, label %%ok\n"
               "fail:\n"
               "  call void @tandem_cabi_record_error()\n"
               "  ret i32 1\n"
               "ok:\n"
               "  ret i32 0\n}\n\n",
               mod, mod);
    buf_printf(out,
               "define ptr @tdm_%s_last_error() {\nentry:\n"
               "  %%p = call ptr @tandem_cabi_last_error_tls()\n"
               "  ret ptr %%p\n}\n\n",
               mod);
    buf_printf(out,
               "define void @tdm_%s_free(ptr %%p) {\nentry:\n"
               "  call void @tandem_cabi_free_ptr(ptr %%p)\n"
               "  ret void\n}\n\n",
               mod);
    buf_printf(out,
               "define void @tdm_%s_free_str(%%tdm_str %%s) {\nentry:\n"
               "  %%p = extractvalue %%tdm_str %%s, 0\n"
               "  call void @tandem_cabi_free_ptr(ptr %%p)\n"
               "  ret void\n}\n\n",
               mod);
    buf_printf(out,
               "define void @tdm_%s_free_array(%%tdm_slice %%s) {\nentry:\n"
               "  %%p = extractvalue %%tdm_slice %%s, 0\n"
               "  call void @tandem_cabi_free_ptr(ptr %%p)\n"
               "  ret void\n}\n\n",
               mod);
}

static const char *signature(FnNode *fn) {
    if (fn->info->isMem) return "i64 %self, i32 %argc, ptr %argv";
    return "i64 %self, i32 %argc, i64 %a0, i64 %a1, i64 %a2, i64 %a3, i64 %a4, i64 %a5";
}

// The same signature with names dropped, for declaring a function that another
// partition defines.
static const char *signature_types(FnNode *fn) {
    if (fn->info->isMem) return "i64, i32, ptr";
    return "i64, i32, i64, i64, i64, i64, i64, i64, i64";
}

// Emits every function and records every global. Nothing is written yet.
static void build_module(IRGen *g, Analyzed *a) {
    g->a = a;
    g->hasExceptions = a->hasThrow;
    strmap_init(&g->messageIndex);
    buf_init(&g->globals);
    Program *prog = a->prog;
    module_init_order(prog);
    mark_program_string_appends(a);
    mark_program_length_bounds(a);

    for (int i = 0; i < prog->initOrder.len; i++) {
        Module *m = prog->initOrder.data[i];
        FnNode *init = init_function(m);
        emit_function(g, init,
                      m == prog->mainModule ? "tandem_entry" : str_fmt("t_mod_%d", m->id));
    }

    for (int i = 0; i < prog->modules.len; i++) emit_ns_function(g, prog->modules.data[i]);

    // A shared build's visible surface, made last: every function it forwards
    // to is already emitted by now.
    if (g->shared && g->cabi) {
        declare(g, "tandem_cabi_boot", "void ()");
        declare(g, "tandem_cabi_clear_error", "void ()");
        declare(g, "tandem_cabi_record_error", "void ()");
        declare(g, "tandem_cabi_last_error_tls", "ptr ()");
        declare(g, "tandem_cabi_free_ptr", "void (ptr)");
        for (int i = 0; i < cabi_surface_len(g->cabiSurface); i++)
            emit_cabi_export_stub(g, cabi_surface_at(g->cabiSurface, i));
    } else if (g->shared) {
        for (int i = 0; i < dyn_surface_len(g->surface); i++)
            emit_export_wrapper(g, dyn_surface_at(g->surface, i));
    }

    // Tables used by `import(expr)` when the path is only known at run time.
    {
        Buf body;
        buf_init(&body);
        buf_str(&body, "[");
        for (int i = 0; i < prog->modules.len; i++) {
            if (i) buf_str(&body, ", ");
            buf_printf(&body, "ptr @%s", msg_const(g, prog->modules.data[i]->path));
        }
        buf_str(&body, "]");
        add_global(g, "@tandem_modulepaths",
                   str_fmt("[%d x ptr]", prog->modules.len > 0 ? prog->modules.len : 1),
                   "constant", body.data);
        free(body.data);
    }
    {
        Buf body;
        buf_init(&body);
        buf_str(&body, "[");
        for (int i = 0; i < prog->modules.len; i++) {
            if (i) buf_str(&body, ", ");
            buf_printf(&body, "ptr @t_modns_%d", prog->modules.data[i]->id);
        }
        buf_str(&body, "]");
        add_global(g, "@tandem_nsfns",
                   str_fmt("[%d x ptr]", prog->modules.len > 0 ? prog->modules.len : 1),
                   "constant", body.data);
        free(body.data);
    }

    // Interface names are interned first: doing so may add message constants.
    int nifaces = prog->nextIfaceId;
    {
        Buf body, mems, ranges;
        buf_init(&body);
        buf_init(&mems);
        buf_init(&ranges);
        buf_str(&body, "[");
        buf_str(&mems, "[");
        buf_str(&ranges, "[");
        int nmems = 0;
        if (nifaces > 0) {
            IfaceDecl **by_id =
                (IfaceDecl **)calloc((size_t)nifaces, sizeof(IfaceDecl *));
            for (int i = 0; i < prog->modules.len; i++) {
                Module *m = prog->modules.data[i];
                for (int j = 0; j < m->body.len; j++) {
                    Node *st = m->body.data[j];
                    if (st->kind == N_IFACE_DECL) {
                        IfaceDecl *iface = st->as.ifaceDecl.iface;
                        by_id[iface->id] = iface;
                    }
                }
            }
            for (int i = 0; i < nifaces; i++) {
                if (i) buf_str(&body, ", ");
                buf_printf(&body, "ptr @%s",
                           msg_const(g, by_id[i] ? by_id[i]->name : "?"));
            }
            // What each interface declares, so the run-time check can accept a
            // value by its shape and not only by its class: the checker proves
            // a call against these members, and a method or arrow parameter is
            // checked again at the door. A method member is a field holding a
            // function; a member typed by a type parameter has no run-time
            // annotation and anything satisfies it.
            for (int i = 0; i < nifaces; i++) {
                if (i) buf_str(&ranges, ", ");
                buf_printf(&ranges, "{ i32, i32 } { i32 %d, i32 %d }", nmems,
                           by_id[i] ? by_id[i]->members.len : 0);
                if (!by_id[i]) continue;
                for (int j = 0; j < by_id[i]->members.len; j++) {
                    IfaceMember *m = by_id[i]->members.data[j];
                    int flags = (m->optional ? IFACE_MEM_OPTIONAL : 0) |
                                (m->isMethod ? IFACE_MEM_METHOD : 0);
                    int ann = m->isMethod ? -1 : ann_table_intern(&a->anns, m->ann);
                    if (nmems++) buf_str(&mems, ", ");
                    buf_printf(&mems,
                               "{ ptr, i32, i32 } { ptr @%s, i32 %d, i32 %d }",
                               msg_const(g, m->name), ann, flags);
                }
            }
            free(by_id);
        } else {
            buf_str(&body, "ptr null");
        }
        buf_str(&body, "]");
        // A table with no run still has to hold one entry: the array type is
        // written with a length of at least one, so an empty initializer is not
        // a valid constant.
        if (nmems == 0)
            buf_str(&mems, "{ ptr, i32, i32 } { ptr null, i32 -1, i32 0 }");
        if (nifaces == 0)
            buf_str(&ranges, "{ i32, i32 } { i32 0, i32 0 }");
        buf_str(&ranges, "]");
        buf_str(&mems, "]");
        add_global(g, "@tandem_ifacenames",
                   str_fmt("[%d x ptr]", nifaces > 0 ? nifaces : 1), "constant",
                   body.data);
        add_global(g, "@tandem_ifacemems",
                   str_fmt("[%d x { ptr, i32, i32 }]", nmems > 0 ? nmems : 1),
                   "constant", mems.data);
        add_global(g, "@tandem_ifacerange",
                   str_fmt("[%d x { i32, i32 }]", nifaces > 0 ? nifaces : 1),
                   "constant", ranges.data);
        free(body.data);
        free(mems.data);
        free(ranges.data);
    }

    for (int i = 0; i < g->nstrings; i++) {
        StrConst *s = &g->strings[i];
        // The header is Str in runtime/tandem.h: tag, size, len, cap, the
        // code-point seek cache, the code-point count, then the bytes. The
        // numbers come from runtime/layout.h, which the runtime reads too.
        //
        // The count and the ASCII flag are computed here, once, from the bytes:
        // a literal never has to walk itself to answer `length`, and it can
        // take the indexed path to a code point. A literal has no capacity of
        // its own, so only an ASCII one carries a non-zero capacity word -- it
        // is never written to, and setting the flag is what makes indexing it
        // one load.
        bool ascii = true;
        uint32_t cplen = 0;
        for (size_t i = 0; i < s->len; i++) {
            unsigned char c = (unsigned char)s->text[i];
            if (c & 0x80) ascii = false;
            else cplen++;
        }
        if (!ascii) cplen = str_const_cp_len(s->text, s->len);
        size_t size = (STR_HEADER_BYTES + s->len + 1 + 7) & ~(size_t)7;
        Buf body;
        buf_init(&body);
        buf_printf(&body,
                   "{ i32 1, i32 %zu, i32 %zu, i32 %u, i64 0, i32 %u, i32 0, [%zu x i8] c\"",
                   size, s->len, ascii ? (unsigned)STR_ASCII : 0u, cplen, s->len + 1);
        escape_bytes(&body, s->text, s->len);
        buf_str(&body, "\\00\" }");
        add_global(g, str_fmt("@%s", s->name),
                   str_fmt("{ i32, i32, i32, i32, i64, i32, i32, [%zu x i8] }",
                           s->len + 1),
                   "constant", body.data);
        free(body.data);
        if (s->wide)
            add_global(g, str_fmt("@strv_%s", s->name), "i64", "global", "0");
    }
    for (int i = 0; i < g->nmessages; i++) {
        MsgConst *m = &g->messages[i];
        size_t len = strlen(m->text) + 1;
        Buf body;
        buf_init(&body);
        buf_str(&body, "c\"");
        escape_bytes(&body, m->text, len - 1);
        buf_str(&body, "\\00\"");
        add_global(g, str_fmt("@%s", m->name), str_fmt("[%zu x i8]", len), "constant",
                   body.data);
        free(body.data);
    }

    // Holders for module-level symbols shared across functions or modules;
    // tandem_entry fills each one with a fresh cell before anything runs.
    for (int i = 0; i < a->syms.len; i++) {
        Sym *s = a->syms.data[i];
        if (s->needsGlobal)
            add_global(g, str_fmt("@cell_%d", s->id), "i64", "global", "0");
    }

    int nclasses = prog->nextClassId;
    declare_exception_globals(g);
    declare_location_globals(g);
    Buf refs;
    buf_init(&refs);
    buf_str(&refs, "[");
    if (nclasses == 0) {
        buf_str(&refs, "ptr null");
    } else {
        for (int i = 0; i < nclasses; i++) {
            add_global(g, str_fmt("@cls_%d", i), "i64", "global", "0");
            if (i) buf_str(&refs, ", ");
            buf_printf(&refs, "ptr @cls_%d", i);
        }
    }
    buf_str(&refs, "]");
    add_global(g, "@tandem_classrefs", str_fmt("[%d x ptr]", nclasses > 0 ? nclasses : 1),
               "constant", refs.data);
    free(refs.data);

    AnnNodeVec *anns = &a->anns.nodes;
    {
        Buf body;
        buf_init(&body);
        buf_str(&body, "[");
        if (anns->len == 0) {
            buf_str(&body, "{ i32, i32, i32, i32 } { i32 7, i32 0, i32 0, i32 0 }");
        } else {
            for (int i = 0; i < anns->len; i++) {
                if (i) buf_str(&body, ", ");
                buf_printf(&body, "{ i32, i32, i32, i32 } { i32 %d, i32 %d, i32 %d, i32 %d }",
                           anns->data[i].kind, anns->data[i].a, anns->data[i].b,
                           anns->data[i].pad);
            }
        }
        buf_str(&body, "]");
        add_global(g, "@tandem_anns",
                   str_fmt("[%d x { i32, i32, i32, i32 }]",
                           anns->len > 0 ? anns->len : 1),
                   "constant", body.data);
        free(body.data);
    }
    {
        Buf body;
        buf_init(&body);
        buf_str(&body, "[");
        if (a->anns.params.len == 0) {
            buf_str(&body, "i32 -1");
        } else {
            for (int i = 0; i < a->anns.params.len; i++) {
                if (i) buf_str(&body, ", ");
                buf_printf(&body, "i32 %d", a->anns.params.data[i]);
            }
        }
        buf_str(&body, "]");
        add_global(g, "@tandem_annparams",
                   str_fmt("[%d x i32]", a->anns.params.len > 0 ? a->anns.params.len : 1),
                   "constant", body.data);
        free(body.data);
    }

    // The collector has to see every global slot that holds a Value: module
    // cells, class objects, inline-cache entries and the exception state.
    // They are exactly the i64 globals this module defines. The calls go at
    // the top of tandem_entry, before any Tandem code runs.
    if (g->entry) {
        Buf roots;
        buf_init(&roots);
        declare(g, "tandem_gc_add_root", "void (ptr)");
        for (int i = 0; i < g->ngdefs; i++) {
            GlobalDef *d = &g->gdefs[i];
            if (strcmp(d->linkage, "global") != 0 || strcmp(d->type, "i64") != 0)
                continue;
            buf_printf(&roots, "  call void @tandem_gc_add_root(ptr %s)\n", d->name);
        }
        if (roots.len) {
            Buf merged;
            buf_init(&merged);
            buf_add(&merged, roots.data, roots.len);
            buf_add(&merged, g->entry->lines.data, g->entry->lines.len);
            g->entry->lines = merged;
        }
        free(roots.data);
    }
}

// `hidden ` for a shared build, nothing for a program. A library's internal
// symbols must not be interposable: two plugins in one process both define
// `t_fn_7` and `cell_62`, and with default visibility the second one's
// references would bind to the first one's storage.
static const char *visibility(IRGen *g) { return g->shared ? "hidden " : ""; }

// The state a process has one of: which statement is in flight, whether an
// exception is pending, and the shadow stack's head. A program defines them; a
// library declares them, so its `throw` is the host's exception and a host's
// `catch` sees it.
static bool shared_state_global(const char *name) {
    static const char *const names[] = {
        "@tandem_exception_flag", "@tandem_exception_value", "@tandem_here_line",
        "@tandem_here_col", "@tandem_here_file", "@tandem_frame_top",
        "@tandem_exc_line", "@tandem_exc_col", "@tandem_exc_file", NULL,
    };
    for (int i = 0; names[i]; i++)
        if (strcmp(name, names[i]) == 0) return true;
    return false;
}

// Writes one partition of the module: partition 0 defines every global and the
// others declare them, and each partition defines only its own functions.
//
// Splitting lets the backend run in parallel, which is most of the cost of
// compiling a large program: the front end is a few percent of it and code
// generation for a thousand small functions is the rest.
static void write_module(IRGen *g, Buf *out, const int *assign, int partition) {
    // Match the host the compiler was built for; clang compiles the runtime
    // for the same host, so the two always agree. On Darwin the version in
    // the triple has to match clang's own default or it warns (and retargets)
    // on every module it reads, so take it from the SDK's version macro.
#if defined(__APPLE__) && defined(__aarch64__)
#  ifdef __ENVIRONMENT_OS_VERSION_MIN_REQUIRED__
    unsigned v = (unsigned)__ENVIRONMENT_OS_VERSION_MIN_REQUIRED__;
    buf_printf(out, "target triple = \"arm64-apple-macosx%u.%u.%u\"\n\n",
               v / 10000, (v / 100) % 100, v % 100);
#  else
    buf_str(out, "target triple = \"arm64-apple-macosx\"\n\n");
#  endif
#else
    buf_str(out, "target triple = \"x86_64-pc-linux-gnu\"\n\n");
#endif
    if (g->cabi || g->cabiRefs)
        buf_str(out, "%tdm_str = type { ptr, i64 }\n%tdm_slice = type { ptr, i64 }\n\n");

    for (int i = 0; i < g->ngdefs; i++) {
        GlobalDef *d = &g->gdefs[i];
        if (g->shared && !g->cabi && shared_state_global(d->name)) {
            // A library declares the host's state rather than defining its own:
            // the exception in flight, the statement being run and the shadow
            // stack are one thing across the boundary, not one per module.
            buf_printf(out, "%s = external global %s\n", d->name, d->type);
        } else if (strncmp(d->linkage, "external", 8) == 0) {
            // Defined by the runtime: every partition just declares it.
            buf_printf(out, "%s = %s %s\n", d->name, d->linkage, d->type);
        } else if (partition == 0) {
            buf_printf(out, "%s = %s%s %s %s\n", d->name, visibility(g), d->linkage,
                       d->type, d->body);
        } else {
            buf_printf(out, "%s = external %s %s\n", d->name, d->linkage, d->type);
        }
    }
    buf_str(out, "\n");

    for (int i = 0; i < g->ndeclares; i++) {
        const char *sig = g->declares[i].sig;
        const char *space = strchr(sig, ' ');
        size_t ret_len = space ? (size_t)(space - sig) : strlen(sig);
        buf_printf(out, "declare %.*s @%s%s\n", (int)ret_len, sig, g->declares[i].name,
                   space ? space + 1 : "()");
    }
    // A function in another partition is only referenced, never defined here.
    for (int i = 0; i < g->nfns; i++) {
        if (assign[i] == partition) continue;
        buf_printf(out, "declare i64 @%s(%s)\n", g->fns[i]->name,
                   signature_types(g->fns[i]->fn));
    }
    buf_str(out, "\n");

    // The wide literals, allocated once, defined ahead of every function so the
    // call `tandem_entry` makes needs no declaration of its own. An ASCII literal
    // stays the const object: its count is its byte length and its index is its
    // byte offset, so nothing is gained by a copy, and the corpus pays nothing
    // for the shape that needs one. An ASCII literal stays the const object: its count is its
    // byte length and its index is its byte offset, so nothing is gained by a
    // copy, and the corpus pays nothing for the shape that needs one.
    int entry_part = -1;
    for (int i = 0; i < g->nfns; i++) {
        if (g->fns[i] == g->entry) entry_part = assign[i];
    }
    if (partition == entry_part) {
        buf_printf(out, "define %si64 @tandem_str_lits(i64 %%self) {\nentry:\n", visibility(g));
        for (int i = 0; i < g->nstrings; i++) {
            StrConst *s = &g->strings[i];
            if (!s->wide) continue;
            if (g_wasm_target)
                buf_printf(out,
                           "  %%lit%d = call i64 @tandem_str_new(ptr getelementptr (i8, "
                           "ptr @%s, i64 %d), i32 %zu)\n  store i64 %%lit%d, ptr "
                           "@strv_%s, align 8\n",
                           i, s->name, STR_HEADER_BYTES, s->len, i, s->name);
            else
                buf_printf(out,
                           "  %%lit%d = call i64 @tandem_str_new(ptr getelementptr (i8, "
                           "ptr @%s, i64 %d), i64 %zu)\n  store i64 %%lit%d, ptr "
                           "@strv_%s, align 8\n",
                           i, s->name, STR_HEADER_BYTES, s->len, i, s->name);
        }
        buf_printf(out, "  ret i64 %s\n}\n\n", u64s(V_UNDEF));
    }

    bool any_alwaysinline = false;
    for (int i = 0; i < g->nfns; i++) {
        if (assign[i] != partition) continue;
        FnEmitter *f = g->fns[i];
        if (f->cRetType) {
            // A C-ABI export stub: its signature is C, not the Tandem calling
            // convention, and it is the visible surface of the module.
            buf_printf(out, "define %s @%s(%s) {\nentry:\n", f->cRetType, f->name,
                       f->cParams);
            buf_add(out, f->allocas.data ? f->allocas.data : "", f->allocas.len);
            buf_add(out, f->lines.data ? f->lines.data : "", f->lines.len);
            if (!f->terminated) buf_str(out, "  unreachable\n");
            buf_str(out, "}\n\n");
            continue;
        }
        // The export wrappers are the surface a loader calls, so they are the
        // one thing a shared build leaves visible.
        const char *vis = strncmp(f->name, "tdm_export_", 11) == 0 ? "" : visibility(g);
        // A leaf user function is the one case where the inliner's size
        // heuristic costs a call boundary, which is also a shadow frame on
        // every call. Nothing in it can recurse (it names no @t_fn_), so
        // forcing the inline is safe, with two limits:
        //
        //  - a body past 800 lines is left alone so code size stays bounded;
        //  - only a single call site is forced. Duplicating a loop-heavy body
        //    at several sites puts every copy beside the caller's live values,
        //    and clang then spills the loop's invariants: the Levenshtein DP
        //    function raised rows 2048 from 67.4M to 80.4M instructions that
        //    way. A function with several call sites keeps its own body.
        bool ai = f->fn->info && f->fn->info->alwaysInline;
        if (!ai && strcmp(f->name, "tandem_entry") != 0 &&
            strncmp(f->name, "tdm_export_", 11) != 0 && f->lines.data &&
            !strstr(f->lines.data, "@t_fn_")) {
            int nl = 0;
            for (const char *q = f->lines.data; *q; q++)
                if (*q == '\n') nl++;
            char call[80];
            snprintf(call, sizeof call, "@%s(", f->name);
            int sites = 0;
            for (int j = 0; j < g->nfns; j++) {
                if (j == i || !g->fns[j]->lines.data) continue;
                const char *q = g->fns[j]->lines.data;
                while ((q = strstr(q, call)) != NULL) {
                    sites++;
                    q += strlen(call);
                }
            }
            if (nl <= 800 && sites == 1) ai = true;
        }
        if (ai) any_alwaysinline = true;
        buf_printf(out, "define %si64 @%s(%s)%s {\n", vis, f->name,
                   signature(f->fn), ai ? " #0" : "");
        buf_str(out, "entry:\n");
        buf_add(out, f->allocas.data ? f->allocas.data : "", f->allocas.len);
        buf_add(out, f->lines.data ? f->lines.data : "", f->lines.len);
        if (!f->terminated) buf_printf(out, "  ret i64 %s\n", u64s(V_UNDEF));
        buf_str(out, "}\n\n");
    }
    if (any_alwaysinline) buf_str(out, "attributes #0 = { alwaysinline }\n\n");
    for (int k = 0; k < TBAA_FIELDS; k++) {
        buf_printf(out, "!%d = !{!\"tandem_field_%d\", !%d, i64 0}\n",
                   1000 + 2 * k, k, 1001 + 2 * k);
        buf_printf(out, "!%d = !{!\"tandem_field_type\", !2000, i64 0}\n",
                   1001 + 2 * k);
    }
    buf_printf(out, "!2000 = !{!\"omnipotent char\", !2001, i64 0}\n");
    buf_printf(out, "!2001 = !{!\"Simple C/C++ TBAA\"}\n");
    if (g->shared && partition == 0) emit_shared_surface(g, out);
}

static int compare_by_size_desc(const void *pa, const void *pb) {
    const FnEmitter *a = *(const FnEmitter *const *)pa;
    const FnEmitter *b = *(const FnEmitter *const *)pb;
    size_t sa = a->lines.len + a->allocas.len;
    size_t sb = b->lines.len + b->allocas.len;
    if (sa != sb) return sa > sb ? -1 : 1;
    return 0;
}

// Assigns each function to a partition, largest first, always to whichever
// partition has the least work so far.
static void assign_partitions(IRGen *g, int n, int *assign) {
    FnEmitter **sorted =
        (FnEmitter **)malloc((size_t)(g->nfns > 0 ? g->nfns : 1) * sizeof(FnEmitter *));
    for (int i = 0; i < g->nfns; i++) sorted[i] = g->fns[i];
    qsort(sorted, (size_t)g->nfns, sizeof(FnEmitter *), compare_by_size_desc);

    size_t *load = (size_t *)calloc((size_t)n, sizeof(size_t));
    for (int i = 0; i < g->nfns; i++) {
        int best = 0;
        for (int p = 1; p < n; p++) {
            if (load[p] < load[best]) best = p;
        }
        for (int j = 0; j < g->nfns; j++) {
            if (g->fns[j] == sorted[i]) {
                assign[j] = best;
                break;
            }
        }
        load[best] += sorted[i]->lines.len + sorted[i]->allocas.len + 1;
    }
    free(load);
    free(sorted);
}

static void check_all_functions_emitted(IRGen *g) {
    // Every t_fn_N that is called has to be defined somewhere; LLVM would only
    // report the name, so say which function is missing.
    IntMap defined;
    memset(&defined, 0, sizeof defined);
    for (int i = 0; i < g->nfns; i++) {
        const char *name = g->fns[i]->name;
        if (strncmp(name, "t_fn_", 5) == 0)
            imap_put(&defined, atoi(name + 5), g->fns[i]->fn);
    }
    for (int i = 0; i < g->nfns; i++) {
        FnEmitter *f = g->fns[i];
        for (const char *at = f->lines.data ? f->lines.data : ""; (at = strstr(at, "@t_fn_")); at += 6) {
            int id = atoi(at + 6);
            if (!imap_get(&defined, id))
                fatal_error("internal error: %s calls t_fn_%d, which was never emitted",
                            f->name, id);
        }
    }
}

void generate_ir(Analyzed *a, Buf *out) {
    IRGen g;
    memset(&g, 0, sizeof g);
    build_module(&g, a);
    check_all_functions_emitted(&g);
    int *assign = (int *)calloc((size_t)(g.nfns > 0 ? g.nfns : 1), sizeof(int));
    write_module(&g, out, assign, 0);
    free(assign);
}

// The whole library surface in one module. A library is small (it is an entry
// module and whatever it imports) and its symbols are hidden, so splitting it
// would buy nothing and cost a merge of the manifest and the entry point.
void generate_library_ir(Analyzed *a, DynSurface *d, Buf *out) {
    IRGen g;
    memset(&g, 0, sizeof g);
    g.shared = true;
    g.surface = d;
    build_module(&g, a);
    check_all_functions_emitted(&g);
    int *assign = (int *)calloc((size_t)(g.nfns > 0 ? g.nfns : 1), sizeof(int));
    write_module(&g, out, assign, 0);
    free(assign);
}

// The C-ABI library: the module's exports as plain C functions, the TDMCAB1
// manifest, and the fixed init/free/last_error entries. The runtime is linked
// into this image (build.c merges its hidden IR), so the module is
// self-contained.
void generate_cabi_library_ir(Analyzed *a, CAbiSurface *s, Buf *out) {
    IRGen g;
    memset(&g, 0, sizeof g);
    g.shared = true;
    g.cabi = true;
    g.cabiSurface = s;
    build_module(&g, a);
    check_all_functions_emitted(&g);
    int *assign = (int *)calloc((size_t)(g.nfns > 0 ? g.nfns : 1), sizeof(int));
    write_module(&g, out, assign, 0);
    free(assign);
}

// How many partitions a program is worth splitting into. Below a few dozen
// functions a single module is faster, because a second clang start-up costs
// more than it saves.
static int choose_partition_count(int nfns, int max_parts) {
    if (nfns < 64) return 1;
    int n = nfns / 64;
    if (n > max_parts) n = max_parts;
    return n < 1 ? 1 : n;
}

// Writes the program as up to `max_parts` modules that can be compiled in
// parallel and linked together. Returns how many were written; `outs` must
// have room for `max_parts` Bufs, each already initialised.
//
// The whole program is emitted once and then split, so calling this twice for
// the same analysis would produce nothing the second time.
int generate_ir_partitions(Analyzed *a, Buf **outs, int max_parts) {
    IRGen g;
    memset(&g, 0, sizeof g);
    build_module(&g, a);
    check_all_functions_emitted(&g);
    int n = choose_partition_count(g.nfns, max_parts);
    int *assign = (int *)calloc((size_t)(g.nfns > 0 ? g.nfns : 1), sizeof(int));
    if (n > 1) assign_partitions(&g, n, assign);
    for (int p = 0; p < n; p++) write_module(&g, outs[p], assign, p);
    free(assign);
    return n;
}

