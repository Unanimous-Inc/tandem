// Lowering from the analysed tree to our own IR, for the own backend.
//
// Temporary home until the S1 lowering unit lands: covers the integer core
// (i64 arithmetic, comparisons, if/while/for, break/continue, calls, globals,
// return) and the minimal std surface examples/01-hello.tdm uses (string
// literals, println/print, string index and method calls, constant folding of
// numeric and string expressions).

#include "x64.h"
#include "ast.h"
#include "builtins.h"
#include "x64_closure.h"
#include "x64_eh.h"
#include "../runtime/layout.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define TAG_PTR_V 0x7FFA000000000000ULL
#define TAG_IMM_V 0x7FF9000000000000ULL
#define V_FALSE_V TAG_IMM_V
#define V_TRUE_V (TAG_IMM_V | 1ULL)
#define V_NULL_V (TAG_IMM_V | 2ULL)
#define V_UNDEF_V (TAG_IMM_V | 3ULL)
#define IFACE_MEM_OPTIONAL 1
#define IFACE_MEM_METHOD 2

typedef struct {
    int sym_id;
    IrVal ptr;     // alloca or global address value
    IrType ty;
    bool is_global;
    const char *gname;
    bool is_cell;  // the slot holds a Cell value (a captured variable)
} Var;

typedef struct {
    FnNode *fn;
    IrFunc *irf;
    char *name;
} FnMap;

typedef struct {
    int sym_id;
    Node *init;
} InitMap;

typedef struct {
    IrModule *mod;
    IrFunc *f;
    IrBuilder b;
    int tier;
    int tmp;
    Var *vars;
    int nvars, capvars;
    FnMap *fns;
    int nfns, capfns;
    InitMap *inits;
    int ninits, capinits;
    IrBlock *brk[64];
    IrBlock *cont[64];
    const char *brk_name[64];
    const char *cont_name[64];
    const char *pending_label;
    int nloops;
    IrType ret;
    bool terminated;
    int strseq;
    // string literal intern cache
    char **str_vals;
    size_t *str_lens;
    char **str_names;
    int nstrs, capstrs;
    bool std_tier;
    bool runtime_module;
    bool has_this;
    IrVal this_val;
    IrBlock *catch_blocks[64];
    int ncatch;
    bool is_entry;
    int *gsyms;
    int ngsyms, capgsyms;
    // C-string literals passed by address to runtime member lookups.
    char **cstr_vals;
    char **cstr_names;
    int ncstrs, capcstrs;
    // Exception lowering for the function being lowered (x64_eh.c).
    EhHost ehhost;
    EhState *eh;
    // Shadow-stack frame slot of the named function being lowered: the entry
    // pushes it, every exit pops it, and Error.stack walks the chain.
    IrVal frame_slot;
    bool frame_pushed;
    Analyzed *an;
    IrBlock *chain_ends[64];
    IrVal chain_slots[64];
    int chain_depth;
} L;

static void init_add(L *l, int sym_id, Node *init) {
    if (l->ninits == l->capinits) {
        l->capinits = l->capinits ? l->capinits * 2 : 32;
        l->inits = (InitMap *)realloc(l->inits, (size_t)l->capinits * sizeof(InitMap));
    }
    l->inits[l->ninits++] = (InitMap){sym_id, init};
}

static Node *init_of(L *l, int sym_id) {
    for (int i = l->ninits - 1; i >= 0; i--)
        if (l->inits[i].sym_id == sym_id) return l->inits[i].init;
    return NULL;
}

static void var_add(L *l, int sym_id, IrVal ptr, IrType ty, bool is_global,
                    const char *gname) {
    if (l->nvars == l->capvars) {
        l->capvars = l->capvars ? l->capvars * 2 : 32;
        l->vars = (Var *)realloc(l->vars, (size_t)l->capvars * sizeof(Var));
    }
    l->vars[l->nvars++] = (Var){sym_id, ptr, ty, is_global, gname, false};
}

static IrVal emit_inst(L *l, IrInst *i);
static void exc_check(L *l);

static void var_add_cell(L *l, int sym_id, IrVal ptr) {
    var_add(l, sym_id, ptr, IR_T_I64, false, NULL);
    l->vars[l->nvars - 1].is_cell = true;
}

static IrVal var_read(L *l, Var *v) {
    if (v->is_cell) {
        IrVal cell = emit_inst(l, ir_load(&l->b, v->ptr, IR_T_I64, 8));
        return x64_closure_cell_get(&l->b, cell);
    }
    if (l->std_tier)
        return emit_inst(l, ir_load(&l->b, v->ptr, IR_T_I64, 8));
    return emit_inst(l, ir_load(&l->b, v->ptr, v->ty, 8));
}

static void rt_call_void(L *l, const char *name, const IrType *pt,
                         const IrVal *args, uint32_t n);

static void freeze_owned_string(L *l, IrVal v) {
    if (!l->std_tier) return;
    IrType pt[1] = {IR_T_I64};
    rt_call_void(l, "tandem_str_freeze", pt, &v, 1);
}

static bool is_self_append(Node *assign) {
    if (!assign || assign->kind != N_ASSIGN) return false;
    Node *target = assign->as.assign.target;
    Node *value = assign->as.assign.value;
    if (target->kind != N_NAME || !target->as.name.sym) return false;
    if (value->kind != N_BINARY || value->as.binary.op != OP_ADD) return false;
    Node *left = value->as.binary.left;
    return left->kind == N_NAME && left->as.name.sym == target->as.name.sym;
}

static void var_write(L *l, Var *v, IrVal val) {
    if (v->is_cell) {
        IrVal cell = emit_inst(l, ir_load(&l->b, v->ptr, IR_T_I64, 8));
        x64_closure_cell_set(&l->b, cell, val);
        return;
    }
    ir_store(&l->b, v->ptr, val, 8);
}

static Var *var_find(L *l, int sym_id) {
    for (int i = l->nvars - 1; i >= 0; i--)
        if (l->vars[i].sym_id == sym_id) return &l->vars[i];
    return NULL;
}

static void fn_add(L *l, FnNode *fn, IrFunc *irf, const char *name) {
    if (l->nfns == l->capfns) {
        l->capfns = l->capfns ? l->capfns * 2 : 16;
        l->fns = (FnMap *)realloc(l->fns, (size_t)l->capfns * sizeof(FnMap));
    }
    l->fns[l->nfns++] = (FnMap){fn, irf, strdup(name)};
}

static FnMap *fn_find(L *l, FnNode *fn) {
    for (int i = 0; i < l->nfns; i++)
        if (l->fns[i].fn == fn) return &l->fns[i];
    return NULL;
}

static IrVal emit_inst(L *l, IrInst *i) {
    if (!i) return IR_NOVAL;
    return i->id;
}

// ---- runtime calls --------------------------------------------------------

static void rt_declare(L *l, const char *name, IrSig *sig) {
    if (!ir_module_find_func(l->mod, name))
        ir_module_declare(l->mod, ir_strdup(l->mod, name), sig);
}

static IrVal rt_call(L *l, const char *name, IrType ret, const IrType *pt,
                     const IrVal *args, uint32_t n) {
    IrSig *sig = ir_sig(l->mod, ret, n, pt, false);
    rt_declare(l, name, sig);
    IrVal v = emit_inst(l, ir_call(&l->b, name, sig, args, n, IR_CALL_NO_FAST));
    exc_check(l);
    return v;
}

static void rt_call_void(L *l, const char *name, const IrType *pt,
                         const IrVal *args, uint32_t n) {
    IrSig *sig = ir_sig(l->mod, IR_T_VOID, n, pt, false);
    rt_declare(l, name, sig);
    ir_call(&l->b, name, sig, args, n, IR_CALL_NO_FAST);
    exc_check(l);
}

// An alloca placed in the function's entry block, wherever it is asked for.
// The verifier requires every alloca to sit in the entry block.
static IrVal entry_alloca(L *l, uint32_t bytes, uint32_t align) {
    IrBlock *entry = ir_func_entry(l->f);
    IrBlock *saved = l->b.block;
    IrInst *saved_before = l->b.before;
    if (entry && entry->last && ir_op_is_terminator(entry->last->op))
        ir_builder_before(&l->b, entry->last);
    else
        ir_builder_at(&l->b, entry);
    IrInst *a = ir_alloca(&l->b, bytes, align);
    l->b.block = saved;
    l->b.before = saved_before;
    return a ? a->id : IR_NOVAL;
}

static IrVal i32_const(L *l, int v) {
    return emit_inst(l, ir_const_int(&l->b, IR_T_I32, v));
}

static IrVal box_bool(L *l, IrVal b) {
    IrVal z = emit_inst(l, ir_conv(&l->b, IR_ZEXT, b, IR_T_I64));
    IrVal tag = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)TAG_IMM_V));
    return emit_inst(l, ir_bin(&l->b, IR_OR, z, tag));
}

static const char *intern_cstring(L *l, const char *s) {
    for (int i = 0; i < l->ncstrs; i++)
        if (strcmp(l->cstr_vals[i], s) == 0) return l->cstr_names[i];
    char name[64];
    snprintf(name, sizeof name, ".Lc%d", l->ncstrs);
    uint32_t len = (uint32_t)strlen(s) + 1;
    ir_module_global(l->mod, ir_strdup(l->mod, name), len, 1, true, false, s, len)
        ->is_internal = true;
    if (l->ncstrs == l->capcstrs) {
        l->capcstrs = l->capcstrs ? l->capcstrs * 2 : 16;
        l->cstr_vals = (char **)realloc(l->cstr_vals, (size_t)l->capcstrs * sizeof(char *));
        l->cstr_names = (char **)realloc(l->cstr_names, (size_t)l->capcstrs * sizeof(char *));
    }
    l->cstr_vals[l->ncstrs] = strdup(s);
    l->cstr_names[l->ncstrs] = strdup(name);
    l->ncstrs++;
    return l->cstr_names[l->ncstrs - 1];
}

static void extern_global_store32(L *l, const char *name, IrVal v) {
    if (!ir_module_find_global(l->mod, name))
        ir_module_global(l->mod, ir_strdup(l->mod, name), 4, 4, false, true, NULL, 0);
    IrVal addr = emit_inst(l, ir_global_addr(&l->b, name));
    ir_store(&l->b, addr, v, 4);
}

static void extern_global_store64(L *l, const char *name, IrVal v) {
    if (!ir_module_find_global(l->mod, name))
        ir_module_global(l->mod, ir_strdup(l->mod, name), 8, 8, false, true, NULL, 0);
    IrVal addr = emit_inst(l, ir_global_addr(&l->b, name));
    ir_store(&l->b, addr, v, 8);
}

static IrVal extern_global_load32(L *l, const char *name) {
    if (!ir_module_find_global(l->mod, name))
        ir_module_global(l->mod, ir_strdup(l->mod, name), 4, 4, false, true, NULL, 0);
    IrVal addr = emit_inst(l, ir_global_addr(&l->b, name));
    return emit_inst(l, ir_load(&l->b, addr, IR_T_I32, 4));
}

static IrVal extern_global_load(L *l, const char *name) {
    if (!ir_module_find_global(l->mod, name))
        ir_module_global(l->mod, ir_strdup(l->mod, name), 8, 8, false, true, NULL, 0);
    IrVal addr = emit_inst(l, ir_global_addr(&l->b, name));
    return emit_inst(l, ir_load(&l->b, addr, IR_T_I64, 8));
}

static IrVal cstring_ptr(L *l, const char *s) {
    const char *name = intern_cstring(l, s);
    return emit_inst(l, ir_global_addr(&l->b, name));
}

// truthiness of a boxed value, as an i1 the branch instruction can read.
static void exc_check(L *l) {
    if (l->eh) {
        eh_check(l->eh);
        return;
    }
    if (l->ncatch <= 0) return;
    IrVal flag = extern_global_load32(l, "tandem_exception_flag");
    IrVal zero = i32_const(l, 0);
    IrVal set = emit_inst(l, ir_icmp(&l->b, IR_ICMP_NE, flag, zero));
    IrBlock *ok = ir_block_new(l->f, NULL);
    if (l->ncatch > 0) {
        ir_condbr(&l->b, set, l->catch_blocks[l->ncatch - 1], ok);
        l->terminated = true;
        ir_builder_at(&l->b, ok);
        l->terminated = false;
        return;
    }
    IrBlock *fail = ir_block_new(l->f, NULL);
    ir_condbr(&l->b, set, fail, ok);
    l->terminated = true;
    ir_builder_at(&l->b, fail);
    l->terminated = false;
    if (l->is_entry) {
        IrType pt0[1] = {IR_T_I64};
        IrSig *sig = ir_sig(l->mod, IR_T_VOID, 0, pt0, false);
        rt_declare(l, "tandem_uncaught", sig);
        ir_call(&l->b, "tandem_uncaught", sig, NULL, 0, 0);
        ir_unreachable(&l->b);
    } else if (l->ret == IR_T_VOID) {
        ir_ret_void(&l->b);
    } else {
        ir_ret(&l->b, emit_inst(l, ir_const_int(&l->b, l->ret, 0)));
    }
    l->terminated = true;
    ir_builder_at(&l->b, ok);
    l->terminated = false;
}

static IrVal truthy_val(L *l, IrVal v) {
    IrType pt[1] = {IR_T_I64};
    IrVal a[1] = {v};
    return rt_call(l, "tandem_truthy", IR_T_I1, pt, a, 1);
}

static void emit_chain_check(L *l, IrVal boxed) {
    if (l->chain_depth <= 0) return;
    int d = l->chain_depth - 1;
    IrVal isnull = emit_inst(l, ir_icmp(&l->b, IR_ICMP_EQ, boxed,
                                        emit_inst(l, ir_const_int(&l->b, IR_T_I64,
                                                                  (int64_t)V_NULL_V))));
    IrVal isundef = emit_inst(l, ir_icmp(&l->b, IR_ICMP_EQ, boxed,
                                         emit_inst(l, ir_const_int(&l->b, IR_T_I64,
                                                                   (int64_t)V_UNDEF_V))));
    IrVal nullish = emit_inst(l, ir_bin(&l->b, IR_OR, isnull, isundef));
    IrBlock *cont = ir_block_new(l->f, NULL);
    ir_condbr(&l->b, nullish, l->chain_ends[d], cont);
    l->terminated = true;
    ir_builder_at(&l->b, cont);
    l->terminated = false;
}

static IrVal emit_type_check(L *l, Node *chk, IrVal v) {
    if (l->runtime_module) return v;
    int idx = ann_table_intern(&l->an->anns, chk->as.check.ann);
    IrVal args[2] = {v, i32_const(l, idx)};
    IrType pt[2] = {IR_T_I64, IR_T_I32};
    IrVal ok = rt_call(l, "tandem_is", IR_T_I1, pt, args, 2);
    IrBlock *okb = ir_block_new(l->f, NULL);
    IrBlock *badb = ir_block_new(l->f, NULL);
    ir_condbr(&l->b, ok, okb, badb);
    l->terminated = true;
    ir_builder_at(&l->b, badb);
    l->terminated = false;
    IrVal ea[5] = {cstring_ptr(l, chk->as.check.what ? chk->as.check.what : ""),
                   v, i32_const(l, idx), i32_const(l, chk->line),
                   i32_const(l, chk->col)};
    IrType ept[5] = {IR_T_PTR, IR_T_I64, IR_T_I32, IR_T_I32, IR_T_I32};
    rt_call_void(l, "tandem_type_error", ept, ea, 5);
    ir_unreachable(&l->b);
    l->terminated = true;
    ir_builder_at(&l->b, okb);
    l->terminated = false;
    return v;
}

// ---- compile-time constants ----------------------------------------------

static bool const_str(L *l, Node *n, const char **out, size_t *len) {
    if (!n) return false;
    if (n->kind == N_STR) {
        *out = n->as.str.value;
        *len = n->as.str.len;
        return true;
    }
    if (n->kind == N_NAME) {
        Sym *s = n->as.name.sym;
        if (!s || !s->isConst || s->mutable_) return false;
        Node *init = init_of(l, s->id);
        if (!init) return false;
        return const_str(l, init, out, len);
    }
    if (n->kind == N_BINARY && n->as.binary.op == OP_ADD) {
        const char *a, *b;
        size_t al, bl;
        if (!const_str(l, n->as.binary.left, &a, &al)) return false;
        if (!const_str(l, n->as.binary.right, &b, &bl)) return false;
        char *s = (char *)malloc(al + bl + 1);
        memcpy(s, a, al);
        memcpy(s + al, b, bl);
        s[al + bl] = 0;
        *out = s;
        *len = al + bl;
        // caller owns; intern cache copies it
        return true;
    }
    return false;
}

static bool const_num(Node *n, double *out) {
    if (!n) return false;
    switch (n->kind) {
        case N_NUM:
            if (n->as.num.isWord) return false;
            *out = n->as.num.value;
            return true;
        case N_UNARY:
            if (n->as.unary.op == OP_NEG) {
                double v;
                if (!const_num(n->as.unary.arg, &v)) return false;
                *out = -v;
                return true;
            }
            return false;
        case N_BINARY: {
            double a, b;
            if (!const_num(n->as.binary.left, &a) || !const_num(n->as.binary.right, &b))
                return false;
            switch (n->as.binary.op) {
                case OP_ADD: *out = a + b; return true;
                case OP_SUB: *out = a - b; return true;
                case OP_MUL: *out = a * b; return true;
                case OP_DIV: *out = a / b; return true;
                case OP_MOD: {
                    long long ia = (long long)a, ib = (long long)b;
                    if (ib == 0) return false;
                    *out = (double)(ia % ib);
                    return true;
                }
                default: return false;
            }
        }
        default: return false;
    }
}

// ---- strings and globals --------------------------------------------------

static uint32_t utf8_cp_len(const char *s, size_t len) {
    uint32_t n = 0;
    for (size_t i = 0; i < len;) {
        unsigned char c = (unsigned char)s[i];
        size_t k = 1;
        if (c >= 0xC2 && c <= 0xDF) k = 2;
        else if (c >= 0xE0 && c <= 0xEF) k = 3;
        else if (c >= 0xF0 && c <= 0xF4) k = 4;
        if (i + k > len) k = 1;
        for (size_t j = 1; j < k; j++)
            if (((unsigned char)s[i + j] & 0xC0) != 0x80) k = 1;
        i += k;
        n++;
    }
    return n;
}

static const char *intern_string(L *l, const char *s, size_t len) {
    for (int i = 0; i < l->nstrs; i++)
        if (l->str_lens[i] == len && memcmp(l->str_vals[i], s, len) == 0)
            return l->str_names[i];
    char name[64];
    snprintf(name, sizeof name, ".Lstr%d", l->strseq++);
    bool ascii = true;
    for (size_t i = 0; i < len; i++)
        if ((unsigned char)s[i] & 0x80) ascii = false;
    uint32_t cplen = ascii ? (uint32_t)len : utf8_cp_len(s, len);
    uint32_t size = (uint32_t)((32 + len + 1 + 7) & ~(size_t)7);
    uint8_t *init = (uint8_t *)calloc(size, 1);
    uint32_t tag = 1; // T_STR
    memcpy(init + 0, &tag, 4);
    memcpy(init + 4, &size, 4);
    uint32_t ulen = (uint32_t)len;
    memcpy(init + 8, &ulen, 4);
    uint32_t cap = ascii ? 0x40000000u : 0u; // STR_ASCII only when every byte is ASCII
    memcpy(init + 12, &cap, 4);
    memcpy(init + 24, &cplen, 4);
    memcpy(init + 32, s, len);
    init[32 + len] = 0;
    ir_module_global(l->mod, ir_strdup(l->mod, name), size, 8, true, false, init, size)->is_internal = true;
    free(init);
    if (l->nstrs == l->capstrs) {
        l->capstrs = l->capstrs ? l->capstrs * 2 : 16;
        l->str_vals = (char **)realloc(l->str_vals, (size_t)l->capstrs * sizeof(char *));
        l->str_lens = (size_t *)realloc(l->str_lens, (size_t)l->capstrs * sizeof(size_t));
        l->str_names = (char **)realloc(l->str_names, (size_t)l->capstrs * sizeof(char *));
    }
    char *copy = (char *)malloc(len + 1);
    memcpy(copy, s, len);
    copy[len] = 0;
    l->str_vals[l->nstrs] = copy;
    l->str_lens[l->nstrs] = len;
    l->str_names[l->nstrs] = strdup(name);
    l->nstrs++;
    return l->str_names[l->nstrs - 1];
}

// Emit a tagged string Value (i64 slot holding ptr | TAG_PTR).
static IrVal emit_string_literal(L *l, const char *s, size_t len) {
    const char *name = intern_string(l, s, len);
    IrVal addr = emit_inst(l, ir_global_addr(&l->b, name));
    IrVal raw = emit_inst(l, ir_ptrtoint(&l->b, addr));
    IrVal tag = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)TAG_PTR_V));
    return emit_inst(l, ir_bin(&l->b, IR_OR, raw, tag));
}

// ---- types ----------------------------------------------------------------

static IrType ast_type(Node *n) {
    if (!n || !n->t) return IR_T_I64;
    switch (n->t->k) {
        case TY_BOOLEAN: return IR_T_I1;
        case TY_NUMBER: return n->t->bits == 0 ? IR_T_F64 : IR_T_I64;
        case TY_NEVER: return IR_T_VOID;
        default: return IR_T_I64;
    }
}

static IrVal as_type(L *l, IrVal v, IrType from, IrType to) {
    // In the std slice every value is a boxed i64 Value; static-number
    // conversions would reinterpret those bits as machine numbers.
    if (l->std_tier) {
        if (to == IR_T_I1 && v != IR_NOVAL) return truthy_val(l, v);
        return v;
    }
    if (from == to || v == IR_NOVAL) return v;
    if (to == IR_T_I64 && from == IR_T_I1)
        return emit_inst(l, ir_conv(&l->b, IR_ZEXT, v, IR_T_I64));
    if (to == IR_T_I1 && from == IR_T_I64) {
        IrVal zero = emit_inst(l, ir_const_int(&l->b, IR_T_I64, 0));
        return emit_inst(l, ir_icmp(&l->b, IR_ICMP_NE, v, zero));
    }
    if (to == IR_T_F64) return emit_inst(l, ir_conv(&l->b, IR_SITOFP, v, IR_T_F64));
    if (from == IR_T_F64) return emit_inst(l, ir_conv(&l->b, IR_FPTOSI, v, IR_T_I64));
    return v;
}

// ---- declarations ---------------------------------------------------------


// Walk a function body and create a frame slot (an IR alloca in the entry
// block) for every declaration and parameter before lowering starts.
static void declare_locals(L *l, Node *n) {
    if (!n) return;
    if (n->kind == N_BLOCK) {
        NodeVec *items = &n->as.block.items;
        for (int i = 0; i < items->len; i++) declare_locals(l, items->data[i]);
        return;
    }
    if (n->kind == N_DECL) {
        Sym *s = n->as.decl.sym;
        if (s && !var_find(l, s->id)) {
            IrVal slot = entry_alloca(l, 8, 8);
            IrType ty = ast_type(n->as.decl.init);
            if (l->std_tier) ty = IR_T_I64;
            if (s->captured) var_add_cell(l, s->id, slot);
            else var_add(l, s->id, slot, ty, false, NULL);
        }
        if (n->as.decl.init) declare_locals(l, n->as.decl.init);
        return;
    }
    if (n->kind == N_IF) {
        declare_locals(l, n->as.ifs.then);
        declare_locals(l, n->as.ifs.els);
        return;
    }
    if (n->kind == N_LABEL) {
        declare_locals(l, n->as.label.stmt);
        return;
    }
    if (n->kind == N_WHILE) { declare_locals(l, n->as.whileLoop.body); return; }
    if (n->kind == N_DO_WHILE) { declare_locals(l, n->as.doWhile.body); return; }
    if (n->kind == N_FOR) {
        declare_locals(l, n->as.forLoop.init);
        declare_locals(l, n->as.forLoop.body);
        return;
    }
    if (n->kind == N_FOR_OF) {
        Sym *s = n->as.forOf.sym;
        if (s && !var_find(l, s->id)) {
            IrVal slot = entry_alloca(l, 8, 8);
            if (s->captured) var_add_cell(l, s->id, slot);
            else var_add(l, s->id, slot, IR_T_I64, false, NULL);
        }
        declare_locals(l, n->as.forOf.body);
        return;
    }
    if (n->kind == N_CLASS_DECL) {
        ClassDecl *cls = n->as.classDecl.cls;
        if (cls && cls->sym && !var_find(l, cls->sym->id)) {
            IrVal slot = entry_alloca(l, 8, 8);
            if (cls->sym->captured) var_add_cell(l, cls->sym->id, slot);
            else var_add(l, cls->sym->id, slot, IR_T_I64, false, NULL);
        }
        return;
    }
    if (n->kind == N_DESTRUCTURE) {
        for (int i = 0; i < n->as.destructure.items.len; i++)
            declare_locals(l, n->as.destructure.items.data[i]);
        return;
    }
    if (n->kind == N_TRY) {
        Sym *cs = n->as.tryStmt.sym;
        if (cs && !var_find(l, cs->id)) {
            IrVal slot = entry_alloca(l, 8, 8);
            if (cs->captured) var_add_cell(l, cs->id, slot);
            else var_add(l, cs->id, slot, IR_T_I64, false, NULL);
        }
        declare_locals(l, n->as.tryStmt.body);
        declare_locals(l, n->as.tryStmt.handler);
        declare_locals(l, n->as.tryStmt.finalizer);
        return;
    }
    if (n->kind == N_SWITCH) {
        for (int i = 0; i < n->as.switchStmt.cases.len; i++) {
            Node *cl = n->as.switchStmt.cases.data[i];
            for (int k = 0; k < cl->as.caseClause.body.len; k++)
                declare_locals(l, cl->as.caseClause.body.data[k]);
        }
        return;
    }
}

// ---- expressions ----------------------------------------------------------

static IrVal emit_expr(L *l, Node *n);
static void emit_here(L *l, Node *n);
void mark_program_string_appends(Analyzed *a);
static IrVal ns_global_value(L *l, Module *m);
static void emit_stmt(L *l, Node *n);
static bool cur_block_terminated(L *l);
static IrFunc *ensure_closure_fn(L *l, FnNode *fn);
static IrVal emit_closure_value(L *l, FnNode *fn);
static void emit_class_decl(L *l, ClassDecl *cls);

static IrVal emit_builtin_call_mem(L *l, const char *nm, NodeVec *args);

static IrVal emit_builtin_print(L *l, Node *n, bool newline) {
    NodeVec *args = &n->as.call.args;
    if (args->len > 6)
        return emit_builtin_call_mem(l, newline ? "println" : "print", args);
    IrVal undef = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
    IrVal vals[8];
    uint32_t argc = (uint32_t)args->len;
    vals[0] = undef;
    vals[1] = emit_inst(l, ir_const_int(&l->b, IR_T_I32, (int64_t)argc));
    for (uint32_t k = 0; k < 6; k++) {
        if (k < argc) {
            IrVal a = emit_expr(l, args->data[k]);
            vals[2 + k] = as_type(l, a, ast_type(args->data[k]), IR_T_I64);
        } else {
            vals[2 + k] = undef;
        }
    }
    IrType pt[8] = {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64,
                    IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64};
    IrSig *sig = ir_sig(l->mod, IR_T_I64, 8, pt, false);
    const char *nm = newline ? "tandem_b_println" : "tandem_b_print";
    if (!ir_module_find_func(l->mod, nm))
        ir_module_declare(l->mod, ir_strdup(l->mod, nm), sig);
    return emit_inst(l, ir_call(&l->b, nm, sig, vals, 8, 0));
}

static IrVal emit_runtime_method(L *l, Node *n) {
    // `recv.method(args)` on a string: tandem_str_method(id, self, argc, ...)
    Node *m = n->as.call.callee;
    Node *obj = m->as.member.object;
    int argc = n->as.call.args.len;
    IrVal recv = as_type(l, emit_expr(l, obj), ast_type(obj), IR_T_I64);
    IrVal vals[9];
    vals[0] = emit_inst(l, ir_const_int(&l->b, IR_T_I32, m->as.member.methodId));
    vals[1] = recv;
    vals[2] = emit_inst(l, ir_const_int(&l->b, IR_T_I32, argc));
    IrVal undef = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
    for (int k = 0; k < 6; k++) {
        if (k < argc)
            vals[3 + k] = as_type(l, emit_expr(l, n->as.call.args.data[k]),
                                  ast_type(n->as.call.args.data[k]), IR_T_I64);
        else
            vals[3 + k] = undef;
    }
    IrType pt[9] = {IR_T_I32, IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64,
                    IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64};
    IrSig *sig = ir_sig(l->mod, IR_T_I64, 9, pt, false);
    if (!ir_module_find_func(l->mod, "tandem_str_method"))
        ir_module_declare(l->mod, ir_strdup(l->mod, "tandem_str_method"), sig);
    return emit_inst(l, ir_call(&l->b, "tandem_str_method", sig, vals, 9, 0));
}

static IrVal emit_argv_ptr(L *l, NodeVec *args, IrVal *argc_out) {
    uint32_t n = (uint32_t)args->len;
    bool spread = false;
    for (uint32_t k = 0; k < n; k++)
        if (args->data[k]->kind == N_SPREAD) spread = true;
    if (!spread) {
        *argc_out = i32_const(l, (int)n);
        if (n == 0) return emit_inst(l, ir_const_null(&l->b));
        IrVal buf = entry_alloca(l, n * 8, 8);
        for (uint32_t k = 0; k < n; k++) {
            Node *a = args->data[k];
            IrVal v = as_type(l, emit_expr(l, a), ast_type(a), IR_T_I64);
            IrVal slot = emit_inst(l, ir_gep_const(&l->b, buf, (int64_t)(k * 8)));
            ir_store(&l->b, slot, v, 8);
        }
        return buf;
    }
    // Dynamic argument list: build a temporary array and pass its storage.
    int cap = (int)n * 2 > 8 ? (int)n * 2 : 8;
    IrVal capv = emit_inst(l, ir_const_int(&l->b, IR_T_I64, cap));
    IrType p1[1] = {IR_T_I64};
    IrVal arr = rt_call(l, "tandem_array_new", IR_T_I64, p1, &capv, 1);
    IrType pp[2] = {IR_T_I64, IR_T_I64};
    for (uint32_t k = 0; k < n; k++) {
        Node *a = args->data[k];
        if (a->kind == N_SPREAD) {
            Node *src = a->as.spread.arg;
            IrVal sv = as_type(l, emit_expr(l, src), ast_type(src), IR_T_I64);
            IrVal a3[3] = {sv, i32_const(l, a->line), i32_const(l, a->col)};
            IrType p3[3] = {IR_T_I64, IR_T_I32, IR_T_I32};
            IrVal itstate = rt_call(l, "tandem_iter_begin", IR_T_I64, p3, a3, 3);
            IrBlock *sl = ir_block_new(l->f, NULL);
            IrBlock *sb = ir_block_new(l->f, NULL);
            IrBlock *sd = ir_block_new(l->f, NULL);
            ir_br(&l->b, sl);
            l->terminated = true;
            ir_builder_at(&l->b, sl);
            l->terminated = false;
            IrVal itv = rt_call(l, "tandem_iter_step", IR_T_I64, p1, &itstate, 1);
            IrVal dn = rt_call(l, "tandem_iter_done", IR_T_I1, p1, &itstate, 1);
            ir_condbr(&l->b, dn, sd, sb);
            l->terminated = true;
            ir_builder_at(&l->b, sb);
            l->terminated = false;
            IrVal pa[2] = {arr, itv};
            rt_call_void(l, "tandem_array_push", pp, pa, 2);
            ir_br(&l->b, sl);
            l->terminated = true;
            ir_builder_at(&l->b, sd);
            l->terminated = false;
            continue;
        }
        IrVal v = as_type(l, emit_expr(l, a), ast_type(a), IR_T_I64);
        IrVal pa[2] = {arr, v};
        rt_call_void(l, "tandem_array_push", pp, pa, 2);
    }
    IrVal mask = emit_inst(l, ir_const_int(&l->b, IR_T_I64, 0x0000FFFFFFFFFFFFLL));
    IrVal raw = emit_inst(l, ir_bin(&l->b, IR_AND, arr, mask));
    IrVal obj = emit_inst(l, ir_inttoptr(&l->b, raw));
    IrVal lenslot = emit_inst(l, ir_gep_const(&l->b, obj, 8));
    IrVal len32 = emit_inst(l, ir_load(&l->b, lenslot, IR_T_I32, 4));
    *argc_out = len32;
    IrVal datacell = emit_inst(l, ir_gep_const(&l->b, obj, 16));
    IrVal data = emit_inst(l, ir_load(&l->b, datacell, IR_T_PTR, 8));
    return data;
}

static const char *builtin_fn_name(int bid) {
    static const char *const NAMES[] = {
        "print", "println", "delay", "assert", "number", "string", "boolean",
        "parseint", "parsefloat", "fromcharcode", "fromcodepoint", "isinteger",
        "isfinite", "isnan", "issafeinteger", "settimeout", "setinterval",
        "cleartimeout", "clearinterval", "encodeuri", "encodeuricomponent",
        "decodeuri", "decodeuricomponent", "structuredclone", "stringraw",
        "regexp", "regexpescape", "cstr", "cstrfree", "cstrtext"};
    if (bid < 1 || bid > (int)(sizeof NAMES / sizeof NAMES[0])) return NULL;
    return NAMES[bid - 1];
}

static bool builtin_has_mem(const char *nm) {
    return nm && (strcmp(nm, "print") == 0 || strcmp(nm, "println") == 0 ||
                  strcmp(nm, "stringraw") == 0 || strcmp(nm, "fromcharcode") == 0 ||
                  strcmp(nm, "fromcodepoint") == 0 ||
                  strcmp(nm, "settimeout") == 0 || strcmp(nm, "setinterval") == 0);
}

static IrVal emit_builtin_call_mem(L *l, const char *nm, NodeVec *args) {
    IrVal argc = IR_NOVAL;
    IrVal argv = emit_argv_ptr(l, args, &argc);
    IrVal undef = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
    char fnname[80];
    snprintf(fnname, sizeof fnname, "tandem_b_%s_mem", nm);
    IrVal vals[3] = {undef, argc, argv};
    IrType pt[3] = {IR_T_I64, IR_T_I32, IR_T_PTR};
    return rt_call(l, fnname, IR_T_I64, pt, vals, 3);
}

static IrVal emit_builtin_call(L *l, Node *n, int bid) {
    const char *nm = builtin_fn_name(bid);
    if (!nm) {
        compile_error(n->line, n->col, "the own backend does not know builtin %d", bid);
        return IR_NOVAL;
    }
    NodeVec *args = &n->as.call.args;
    if (args->len > 6 && builtin_has_mem(nm))
        return emit_builtin_call_mem(l, nm, args);
    char fnname[64];
    snprintf(fnname, sizeof fnname, "tandem_b_%s", nm);
    IrVal undef = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
    IrVal vals[8];
    vals[0] = undef;
    vals[1] = i32_const(l, args->len);
    for (int k = 0; k < 6; k++) {
        if (k < args->len) {
            Node *a = args->data[k];
            vals[2 + k] = as_type(l, emit_expr(l, a), ast_type(a), IR_T_I64);
        } else {
            vals[2 + k] = undef;
        }
    }
    emit_here(l, n);
    IrType pt[8] = {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64,
                    IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64};
    return rt_call(l, fnname, IR_T_I64, pt, vals, 8);
}

static IrType own_ffi_type(CType *ct, bool *ok) {
    *ok = true;
    switch (ct->k) {
        case CT_VOID: return IR_T_VOID;
        case CT_BOOL:
        case CT_I8:
        case CT_U8: return IR_T_I8;
        case CT_I16:
        case CT_U16: return IR_T_I16;
        case CT_I32:
        case CT_U32: return IR_T_I32;
        case CT_I64:
        case CT_U64: return IR_T_I64;
        case CT_F64: return IR_T_F64;
        case CT_CSTRING:
        case CT_PTR: return IR_T_PTR;
        case CT_F32: *ok = false; return IR_T_VOID;
    }
    *ok = false;
    return IR_T_VOID;
}

static bool own_ffi_signed(CType *ct) {
    return ct->k == CT_I8 || ct->k == CT_I16 || ct->k == CT_I32 || ct->k == CT_I64;
}

static IrVal own_ffi_arg(L *l, Node *arg, CType *ct, int line, int col) {
    IrVal v = emit_expr(l, arg);
    bool ok = true;
    IrType t = own_ffi_type(ct, &ok);
    if (!ok) {
        compile_error(line, col, "the own backend does not lower this C argument type yet");
        return IR_NOVAL;
    }
    switch (ct->k) {
        case CT_BOOL: {
            IrType pt[1] = {IR_T_I64};
            IrVal args[1] = {as_type(l, v, ast_type(arg), IR_T_I64)};
            IrVal b = rt_call(l, "tandem_truthy", IR_T_I1, pt, args, 1);
            return emit_inst(l, ir_conv(&l->b, IR_ZEXT, b, IR_T_I8));
        }
        case CT_CSTRING: {
            IrType pt[1] = {IR_T_I64};
            IrVal args[1] = {as_type(l, v, ast_type(arg), IR_T_I64)};
            return rt_call(l, "tandem_ffi_cstring_ptr", IR_T_PTR, pt, args, 1);
        }
        case CT_PTR: {
            IrType pt[1] = {IR_T_I64};
            IrVal args[1] = {as_type(l, v, ast_type(arg), IR_T_I64)};
            return rt_call(l, "tandem_ffi_ptr_value", IR_T_PTR, pt, args, 1);
        }
        case CT_F64: {
            IrType pt[1] = {IR_T_I64};
            IrVal args[1] = {as_type(l, v, ast_type(arg), IR_T_I64)};
            return rt_call(l, "tandem_cabi_f64_from_value", IR_T_F64, pt, args, 1);
        }
        case CT_F32:
            compile_error(line, col, "the own backend does not lower a C f32 argument yet");
            return IR_NOVAL;
        default: {
            IrVal x = as_type(l, v, ast_type(arg), IR_T_I64);
            IrType pt[1] = {IR_T_I64};
            IrVal args[1] = {x};
            IrVal w = rt_call(l, own_ffi_signed(ct) ? "tandem_cabi_i64_from_value"
                                                    : "tandem_cabi_u64_from_value",
                              IR_T_I64, pt, args, 1);
            if (t == IR_T_I64) return w;
            return emit_inst(l, ir_conv(&l->b, IR_TRUNC, w, t));
        }
    }
}

static IrVal own_ffi_result(L *l, CType *ct, IrVal r, int line, int col) {
    switch (ct->k) {
        case CT_VOID:
            return emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
        case CT_BOOL: {
            IrVal z = i32_const(l, 0);
            IrVal b = emit_inst(l, ir_icmp(&l->b, IR_ICMP_NE, r, z));
            IrVal n = emit_inst(l, ir_conv(&l->b, IR_ZEXT, b, IR_T_I64));
            IrVal tag = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)TAG_IMM_V));
            return emit_inst(l, ir_bin(&l->b, IR_OR, n, tag));
        }
        case CT_CSTRING: {
            IrType pt[1] = {IR_T_PTR};
            IrVal args[1] = {r};
            return rt_call(l, "tandem_ffi_cstring_view", IR_T_I64, pt, args, 1);
        }
        case CT_PTR: {
            IrType pt[1] = {IR_T_PTR};
            IrVal args[1] = {r};
            return rt_call(l, "tandem_ffi_ptr_view", IR_T_I64, pt, args, 1);
        }
        case CT_F64: {
            IrType pt[1] = {IR_T_F64};
            IrVal args[1] = {r};
            return rt_call(l, "tandem_cabi_value_from_f64", IR_T_I64, pt, args, 1);
        }
        case CT_F32:
            compile_error(line, col, "the own backend does not lower a C floating result yet");
            return IR_NOVAL;
        default: {
            bool ok = true;
            IrType got = own_ffi_type(ct, &ok);
            IrVal w = r;
            if (got != IR_T_I64)
                w = emit_inst(l, ir_conv(&l->b,
                                         own_ffi_signed(ct) ? IR_SEXT : IR_ZEXT, r,
                                         IR_T_I64));
            IrType pt[1] = {IR_T_I64};
            IrVal args[1] = {w};
            return rt_call(l, own_ffi_signed(ct) ? "tandem_cabi_value_from_i64"
                                                 : "tandem_cabi_value_from_u64",
                           IR_T_I64, pt, args, 1);
        }
    }
}

// A direct `extern "c"` call: the machine signature comes from the declared C
// types, Tandem values are converted to and from those types, and the symbol
// is called under its own name (the runtime objects provide it).
static IrVal own_ffi_call(L *l, FnNode *fn, NodeVec *args, int line, int col) {
    uint32_t np = (uint32_t)args->len;
    if (np != (uint32_t)fn->cParams.len) {
        compile_error(line, col, "'%s' expects %u argument(s), got %u", fn->name,
                      fn->cParams.len, np);
        return IR_NOVAL;
    }
    if (np > 32) {
        compile_error(line, col, "too many arguments for C function '%s'", fn->name);
        return IR_NOVAL;
    }
    IrType pt[32];
    for (uint32_t i = 0; i < np; i++) {
        bool ok = true;
        pt[i] = own_ffi_type(fn->cParams.data[i], &ok);
        if (!ok) {
            compile_error(line, col, "the own backend does not lower a C f32 parameter yet");
            return IR_NOVAL;
        }
    }
    bool retok = true;
    IrType rt = own_ffi_type(fn->cRet, &retok);
    if (!retok) {
        compile_error(line, col, "the own backend does not lower a C f32 result yet");
        return IR_NOVAL;
    }
    IrVal vals[32];
    for (uint32_t i = 0; i < np; i++)
        vals[i] = own_ffi_arg(l, args->data[i], fn->cParams.data[i], line, col);
    IrSig *sig = ir_sig(l->mod, rt, np, pt, false);
    if (!ir_module_find_func(l->mod, fn->name))
        ir_module_declare(l->mod, ir_strdup(l->mod, fn->name), sig);
    IrVal r = emit_inst(l, ir_call(&l->b, fn->name, sig, vals, np, IR_CALL_NO_FAST));
    return own_ffi_result(l, fn->cRet, r, line, col);
}

// A call into a declared C-ABI module. The generated host shim owns the C
// calling convention and the conversions; the own IR only passes Tandem values
// and receives one back.
static IrVal emit_cabi_module_call(L *l, FnNode *target, NodeVec *args, int line,
                                   int col) {
    ExternModule *em = target->cabi;
    if (!em || !em->fns) {
        compile_error(line, col, "the own backend cannot resolve an extern module call");
        return IR_NOVAL;
    }
    int fnidx = -1;
    for (int j = 0; j < em->nfns; j++)
        if (em->fns[j] == target) {
            fnidx = j;
            break;
        }
    if (fnidx < 0) {
        compile_error(line, col, "the own backend cannot resolve '%s' in its extern module",
                      target->name);
        return IR_NOVAL;
    }
    for (uint32_t i = 0; i < (uint32_t)args->len; i++)
        if (args->data[i]->kind == N_SPREAD) {
            compile_error(line, col, "the own backend cannot spread into a C ABI module call yet");
            return IR_NOVAL;
        }
    IrVal undef = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
    IrVal vals[6];
    for (uint32_t i = 0; i < 6; i++) {
        if (i < (uint32_t)args->len)
            vals[i] = as_type(l, emit_expr(l, args->data[i]),
                              ast_type(args->data[i]), IR_T_I64);
        else
            vals[i] = undef;
    }
    char name[96];
    snprintf(name, sizeof name, "own_cabi_call_%d_%d", em->id, fnidx);
    IrType pt[6] = {IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64};
    return rt_call(l, name, IR_T_I64, pt, vals, 6);
}

static IrVal emit_call(L *l, Node *n) {
    int bid = n->as.call.builtinId;
    if (bid == B_PRINTLN) return emit_builtin_print(l, n, true);
    if (bid == B_PRINT) return emit_builtin_print(l, n, false);
    if (bid) return emit_builtin_call(l, n, bid);
    Node *callee = n->as.call.callee;
    FnNode *target = n->as.call.target;
    if (l->std_tier && callee && callee->kind == N_MEMBER && !target) {
        Node *obj = callee->as.member.object;
        IrVal recv = as_type(l, emit_expr(l, obj), ast_type(obj), IR_T_I64);
        if (callee->as.member.optional || n->as.call.optional)
            emit_chain_check(l, recv);
        IrVal argc = IR_NOVAL;
        IrVal argv = emit_argv_ptr(l, &n->as.call.args, &argc);
        emit_here(l, n);
        if (callee->as.member.methodId) {
            IrVal args[6] = {i32_const(l, callee->as.member.methodId), recv,
                             argc, argv,
                             i32_const(l, n->line), i32_const(l, n->col)};
            IrType pt[6] = {IR_T_I32, IR_T_I64, IR_T_I32, IR_T_PTR,
                            IR_T_I32, IR_T_I32};
            return rt_call(l, "tandem_method_call", IR_T_I64, pt, args, 6);
        }
        const char *prop = callee->as.member.prop ? callee->as.member.prop : "";
        IrVal args[6] = {recv, cstring_ptr(l, prop), argc, argv,
                         i32_const(l, n->line), i32_const(l, n->col)};
        IrType pt[6] = {IR_T_I64, IR_T_PTR, IR_T_I32, IR_T_PTR,
                        IR_T_I32, IR_T_I32};
        return rt_call(l, "tandem_obj_call", IR_T_I64, pt, args, 6);
    }
    if (!target && callee && callee->kind == N_NAME) {
        Sym *s = callee->as.name.sym;
        if (s && (s->kind == SYM_FN || s->constFn))
            target = s->fn ? s->fn : s->constFn;
    }
    if (target && target->cabi)
        return emit_cabi_module_call(l, target, &n->as.call.args, n->line, n->col);
    if (target && target->isExtern && !target->cabi) {
        if (target->externLazy) {
            compile_error(n->line, n->col, "the own backend cannot resolve lazy symbol '%s'",
                          target->name);
            return IR_NOVAL;
        }
        for (uint32_t i = 0; i < (uint32_t)n->as.call.args.len; i++)
            if (n->as.call.args.data[i]->kind == N_SPREAD) {
                compile_error(n->line, n->col, "the own backend cannot spread into a C call yet");
                return IR_NOVAL;
            }
        return own_ffi_call(l, target, &n->as.call.args, n->line, n->col);
    }
    if (!target) {
        if (l->std_tier && callee) {
            IrVal fnv = as_type(l, emit_expr(l, callee), ast_type(callee), IR_T_I64);
            if (n->as.call.optional) emit_chain_check(l, fnv);
            IrVal argc = IR_NOVAL;
            IrVal argv = emit_argv_ptr(l, &n->as.call.args, &argc);
            emit_here(l, n);
            IrVal args[5] = {fnv, argc, argv,
                             i32_const(l, n->line), i32_const(l, n->col)};
            IrType pt[5] = {IR_T_I64, IR_T_I32, IR_T_PTR, IR_T_I32, IR_T_I32};
            return rt_call(l, "tandem_call", IR_T_I64, pt, args, 5);
        }
        compile_error(n->line, n->col, "the own backend cannot resolve this call yet");
        return IR_NOVAL;
    }
    if (l->std_tier && callee && callee->kind == N_MEMBER &&
        callee->as.member.object->kind == N_THIS &&
        callee->as.member.object->as.thisExpr.isSuper) {
        IrFunc *mf = ensure_closure_fn(l, target);
        IrVal recv = l->has_this ? l->this_val : 0;
        uint32_t ac = (uint32_t)n->as.call.args.len;
        IrVal vals[8];
        vals[0] = recv;
        vals[1] = i32_const(l, (int)ac);
        for (uint32_t k = 0; k < 6; k++)
            vals[2 + k] = k < ac
                ? as_type(l, emit_expr(l, n->as.call.args.data[k]),
                          ast_type(n->as.call.args.data[k]), IR_T_I64)
                : emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
        return emit_inst(l, ir_call(&l->b, mf->name, mf->sig, vals, 8, 0));
    }
    FnMap *fm = target ? fn_find(l, target) : NULL;
    // Lowering an argument can add closure functions and reallocate l->fns,
    // so snapshot the callee data before emitting the arguments.
    const char *fname = fm ? fm->name : NULL;
    IrSig *sig = fm ? fm->irf->sig : NULL;
    bool rest_call = fm && target && target->isDecl && target->info && target->info->isMem;
    for (int i = 0; rest_call && i < (int)target->params.len; i++)
        if (!target->params.data[i]->rest) rest_call = false;
    if (l->std_tier && rest_call) {
        IrVal argc = IR_NOVAL;
        IrVal argv = emit_argv_ptr(l, &n->as.call.args, &argc);
        IrVal zero = emit_inst(l, ir_const_int(&l->b, IR_T_I32, 0));
        IrVal rargs[3] = {argv, zero, argc};
        IrType rpt[3] = {IR_T_PTR, IR_T_I32, IR_T_I32};
        IrVal arr = rt_call(l, "tandem_array_from_range", IR_T_I64, rpt, rargs, 3);
        IrVal callv = emit_inst(l, ir_call(&l->b, fname, sig, &arr, 1, 0));
        exc_check(l);
        return callv;
    }
    bool coroutine_fn = target && (target->isGenerator || target->isAsync);
    if (l->std_tier && target && (!target->isDecl || !fm || coroutine_fn)) {
        IrVal fnv = as_type(l, emit_expr(l, callee), ast_type(callee), IR_T_I64);
        IrVal argc = IR_NOVAL;
        IrVal argv = emit_argv_ptr(l, &n->as.call.args, &argc);
        emit_here(l, n);
        IrVal args[5] = {fnv, argc, argv,
                         i32_const(l, n->line), i32_const(l, n->col)};
        IrType pt[5] = {IR_T_I64, IR_T_I32, IR_T_PTR, IR_T_I32, IR_T_I32};
        return rt_call(l, "tandem_call", IR_T_I64, pt, args, 5);
    }
    if (!fm) {
        compile_error(n->line, n->col, "the own backend cannot resolve '%s'", target->name);
        return IR_NOVAL;
    }
    int argc = n->as.call.args.len;
    IrVal args[32];
    IrType pt[32];
    for (int k = 0; k < argc && k < 32; k++) {
        Node *a = n->as.call.args.data[k];
        IrType want = (sig && (uint32_t)k < sig->nparams) ? sig->params[k] : IR_T_I64;
        pt[k] = want;
        args[k] = as_type(l, emit_expr(l, a), ast_type(a), want);
    }
    (void)pt;
    if ((uint32_t)argc != sig->nparams) {
        for (uint32_t k = (uint32_t)argc; k < sig->nparams && k < 32; k++)
            args[k] = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
        argc = (int)sig->nparams;
    }
    IrVal callv = emit_inst(l, ir_call(&l->b, fname, sig, args, (uint32_t)argc, 0));
    exc_check(l);
    return callv;
}

static IrVal emit_std_binary(L *l, Node *n, BinOp op, IrVal a, IrVal b) {
    int line = n->line, col = n->col;
    const char *name = NULL;
    bool relational = false;
    switch (op) {
        case OP_ADD: name = "tandem_add"; relational = true; break;
        case OP_SUB: name = "tandem_sub"; relational = true; break;
        case OP_MUL: name = "tandem_mul"; relational = true; break;
        case OP_DIV: name = "tandem_div"; relational = true; break;
        case OP_MOD: name = "tandem_mod"; relational = true; break;
        case OP_LT: name = "tandem_lt"; relational = true; break;
        case OP_GT: name = "tandem_gt"; relational = true; break;
        case OP_LE: name = "tandem_le"; relational = true; break;
        case OP_GE: name = "tandem_ge"; relational = true; break;
        case OP_IN: name = "tandem_in"; relational = true; break;
        default: break;
    }
    if (relational) {
        IrVal args[4] = {a, b, i32_const(l, line), i32_const(l, col)};
        IrType pt[4] = {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32};
        return rt_call(l, name, IR_T_I64, pt, args, 4);
    }
    if (op == OP_EQ || op == OP_NE || op == OP_SEQ || op == OP_SNE) {
        bool strict = op == OP_SEQ || op == OP_SNE;
        IrVal args[2] = {a, b};
        IrType pt[2] = {IR_T_I64, IR_T_I64};
        IrVal eq = rt_call(l, strict ? "tandem_strict_eq" : "tandem_loose_eq",
                           IR_T_I1, pt, args, 2);
        if (op == OP_NE || op == OP_SNE) {
            IrVal one = emit_inst(l, ir_const_bool(&l->b, true));
            eq = emit_inst(l, ir_bin(&l->b, IR_XOR, eq, one));
        }
        return box_bool(l, eq);
    }
    const char *bitname = op == OP_BAND   ? "tandem_band"
                          : op == OP_BOR  ? "tandem_bor"
                          : op == OP_BXOR ? "tandem_bxor"
                          : op == OP_SHL  ? "tandem_shl"
                          : op == OP_SHR  ? "tandem_shr"
                          : op == OP_USHR ? "tandem_ushr"
                                          : NULL;
    if (bitname) {
        IrVal args[2] = {a, b};
        IrType pt[2] = {IR_T_I64, IR_T_I64};
        return rt_call(l, bitname, IR_T_I64, pt, args, 2);
    }
    compile_error(n->line, n->col, "the own backend does not lower this std operator yet");
    return IR_NOVAL;
}

static IrFunc *ensure_fn_closure_code(L *l, FnNode *fn) {
    FnMap *fm = fn_find(l, fn);
    if (!fm) return ensure_closure_fn(l, fn);
    if (fm->irf && x64_closure_is_code_sig(fm->irf->sig)) return fm->irf;
    char nm[96];
    snprintf(nm, sizeof nm, "%s_cv", fm->name);
    if (ir_module_find_func(l->mod, nm)) return ir_module_find_func(l->mod, nm);
    IrSig *csig = x64_closure_code_sig(l->mod);
    IrFunc *cv = ir_module_func(l->mod, ir_strdup(l->mod, nm), csig, false);
    IrFunc *sav_f = l->f;
    IrBuilder sav_b = l->b;
    bool sav_term = l->terminated;
    IrType sav_ret = l->ret;
    l->f = cv;
    l->frame_pushed = false;
    ir_builder_init(&l->b, l->mod, cv);
    IrBlock *entry = ir_func_entry(cv);
    ir_builder_at(&l->b, entry);
    l->terminated = false;
    l->ret = IR_T_I64;
    uint32_t np = fm->irf->sig ? fm->irf->sig->nparams : 0;
    IrVal args[32];
    for (uint32_t k = 0; k < np && k < 32; k++)
        args[k] = k < 6 ? (IrVal)(2 + k) : IR_NOVAL;
    IrVal retv = IR_NOVAL;
    if (np <= 6) retv = emit_inst(l, ir_call(&l->b, fm->name, fm->irf->sig, args, np, 0));
    if (fm->irf->sig->ret == IR_T_VOID)
        ir_ret_void(&l->b);
    else if (np <= 6)
        ir_ret(&l->b, retv);
    else
        ir_ret(&l->b, emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V)));
    l->terminated = true;
    l->f = sav_f;
    l->b = sav_b;
    l->terminated = sav_term;
    l->ret = sav_ret;
    return cv;
}

static IrVal emit_closure_value(L *l, FnNode *fn) {
    if (!fn) return IR_NOVAL;
    IrFunc *irf = ensure_fn_closure_code(l, fn);
    if (!irf) return IR_NOVAL;
    uint32_t ncap = (uint32_t)fn->captures.len;
    uint32_t flags = 0;
    if (fn->info && fn->info->isMem) flags |= X64_FN_MEM;
    if (fn->isGenerator) flags |= X64_FN_GEN;
    if (fn->isAsync) flags |= X64_FN_ASYNC;
    uint32_t min_args = fn->info ? (uint32_t)fn->info->minArgs : 0;
    uint32_t max_args = fn->info && fn->info->maxArgs != INT_MAX
                            ? (uint32_t)fn->info->maxArgs
                            : 0xffffffffu;
    IrVal closure = x64_closure_new(&l->b, irf->name, (uint32_t)fn->params.len,
                                    flags, ncap, min_args, max_args);
    if (fn->info) {
        IrVal mask = emit_inst(l, ir_const_int(&l->b, IR_T_I64, 0x0000FFFFFFFFFFFFLL));
        IrVal raw = emit_inst(l, ir_bin(&l->b, IR_AND, closure, mask));
        IrVal ptr = emit_inst(l, ir_inttoptr(&l->b, raw));
        IrVal slot = emit_inst(l, ir_gep_const(&l->b, ptr, OFF_FN_LENGTH));
        ir_store(&l->b, slot, i32_const(l, fn->info->jsLength), 4);
    }
    if (fn->name) {
        IrVal nargs[2] = {closure, cstring_ptr(l, fn->name)};
        IrType npt[2] = {IR_T_I64, IR_T_PTR};
        rt_call_void(l, "tandem_closure_set_name", npt, nargs, 2);
    }
    for (uint32_t k = 0; k < ncap; k++) {
        Sym *cs = fn->captures.data[k];
        Var *v = cs ? var_find(l, cs->id) : NULL;
        if (v && v->is_global) continue;
        if (cs && (cs->kind == SYM_FN || cs->constFn))
            continue;
        // A constructor can be resolved twice, leaving an old capture symbol
        // that the enclosing function no longer declares; its cell stays
        // unused, as it does in the LLVM backend.
        if (!v) continue;
        if (!v->is_cell) {
            compile_error(fn->line, fn->col, "cannot capture '%s' in the own backend",
                          cs && cs->name ? cs->name : "?");
            return IR_NOVAL;
        }
        IrVal cell = emit_inst(l, ir_load(&l->b, v->ptr, IR_T_I64, 8));
        x64_closure_set_cell(&l->b, closure, k, cell);
    }
    return closure;
}

static IrVal libc_malloc(L *l, uint32_t bytes) {
    IrType p1[1] = {IR_T_I64};
    IrSig *sig = ir_sig(l->mod, IR_T_PTR, 1, p1, false);
    rt_declare(l, "malloc", sig);
    IrVal sz = emit_inst(l, ir_const_int(&l->b, IR_T_I64, bytes));
    IrVal args[1] = {sz};
    return emit_inst(l, ir_call(&l->b, "malloc", sig, args, 1, 0));
}

static IrVal name_table_ptr(L *l, StrVec *names) {
    uint32_t n = (uint32_t)names->len;
    if (!n) return emit_inst(l, ir_const_null(&l->b));
    IrVal buf = libc_malloc(l, n * 8);
    for (uint32_t i = 0; i < n; i++) {
        IrVal p = cstring_ptr(l, names->data[i]);
        IrVal slot = emit_inst(l, ir_gep_const(&l->b, buf, (int64_t)(i * 8)));
        ir_store(&l->b, slot, p, 8);
    }
    return buf;
}

static IrVal class_global_addr(L *l, ClassDecl *cls) {
    char nm[32];
    snprintf(nm, sizeof nm, "cls_%d", cls->classId);
    if (!ir_module_find_global(l->mod, nm))
        ir_module_global(l->mod, ir_strdup(l->mod, nm), 8, 8, false, false, NULL, 0);
    return emit_inst(l, ir_global_addr(&l->b, ir_strdup(l->mod, nm)));
}

static IrVal class_value(L *l, ClassDecl *cls) {
    if (!cls) return emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
    if (cls->isNative && cls->nativeGlobal) return extern_global_load(l, cls->nativeGlobal);
    Var *v = cls->sym ? var_find(l, cls->sym->id) : NULL;
    if (v) return var_read(l, v);
    IrVal addr = class_global_addr(l, cls);
    return emit_inst(l, ir_load(&l->b, addr, IR_T_I64, 8));
}

static void emit_class_decl(L *l, ClassDecl *cls) {
    if (!cls || cls->isNative) return;
    if (cls->emitted) return;
    cls->emitted = true;
    if (cls->parent && !cls->parent->isNative) emit_class_decl(l, cls->parent);

    StrVec fieldNames;
    memset(&fieldNames, 0, sizeof fieldNames);
    for (int i = 0; i < cls->fields.len; i++)
        vec_push(fieldNames, cls->fields.data[i]->name);
    StrVec staticNames;
    memset(&staticNames, 0, sizeof staticNames);
    for (int i = 0; i < cls->statics.len; i++)
        vec_push(staticNames, cls->statics.data[i]->name);
    IrVal fieldsPtr = name_table_ptr(l, &fieldNames);
    IrVal staticsPtr = name_table_ptr(l, &staticNames);

    IrVal parentVal = class_value(l, cls->parent);
    IrVal namep = cstring_ptr(l, cls->name);
    IrVal a6[6] = {namep, parentVal, i32_const(l, (int)cls->fields.len), fieldsPtr,
                   i32_const(l, (int)cls->statics.len), staticsPtr};
    IrType p6[6] = {IR_T_PTR, IR_T_I64, IR_T_I32, IR_T_PTR, IR_T_I32, IR_T_PTR};
    IrVal cv = rt_call(l, "tandem_class_new", IR_T_I64, p6, a6, 6);

    for (int i = 0; i < cls->methods.len; i++) {
        FnNode *m = cls->methods.data[i];
        if (!m || m->isAbstract) continue;
        IrVal mv = emit_closure_value(l, m);
        int kind = m->isStatic ? 1 : m->isGetter ? 2 : m->isSetter ? 3 : 0;
        IrVal ma[4] = {cv, cstring_ptr(l, m->name ? m->name : ""), mv,
                       i32_const(l, kind)};
        IrType mp[4] = {IR_T_I64, IR_T_PTR, IR_T_I64, IR_T_I32};
        rt_call_void(l, "tandem_class_add_method", mp, ma, 4);
    }
    if (cls->ctorFn) {
        IrVal ctor = emit_closure_value(l, cls->ctorFn);
        IrVal ca[2] = {cv, ctor};
        IrType cp[2] = {IR_T_I64, IR_T_I64};
        rt_call_void(l, "tandem_class_set_ctor", cp, ca, 2);
    }
    if (cls->fieldInitFn) {
        IrVal fi = emit_closure_value(l, cls->fieldInitFn);
        IrVal fa[2] = {cv, fi};
        IrType fp[2] = {IR_T_I64, IR_T_I64};
        rt_call_void(l, "tandem_class_set_field_init", fp, fa, 2);
    }
    for (int i = 0; i < cls->ifaces.len; i++) {
        IrVal ia[2] = {cv, i32_const(l, cls->ifaces.data[i]->id)};
        IrType ip[2] = {IR_T_I64, IR_T_I32};
        rt_call_void(l, "tandem_class_add_interface", ip, ia, 2);
    }
    if (cls->sym) {
        Var *v = var_find(l, cls->sym->id);
        if (v) {
            var_write(l, v, cv);
        } else {
            IrVal slot = entry_alloca(l, 8, 8);
            ir_store(&l->b, slot, cv, 8);
            var_add(l, cls->sym->id, slot, IR_T_I64, false, NULL);
        }
        IrVal ca = class_global_addr(l, cls);
        ir_store(&l->b, ca, cv, 8);
    }
    if (cls->statics.len && cls->staticInitFn) {
        IrFunc *sif = ensure_closure_fn(l, cls->staticInitFn);
        if (sif) {
            IrVal u = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
            IrVal vals[8] = {cv, i32_const(l, 0), u, u, u, u, u, u};
            emit_inst(l, ir_call(&l->b, sif->name, sif->sig, vals, 8, 0));
        }
    }
}

static IrVal field_slot(L *l, IrVal obj, int idx) {
    IrVal mask = emit_inst(l, ir_const_int(&l->b, IR_T_I64, 0x0000FFFFFFFFFFFFLL));
    IrVal raw = emit_inst(l, ir_bin(&l->b, IR_AND, obj, mask));
    IrVal ptr = emit_inst(l, ir_inttoptr(&l->b, raw));
    return emit_inst(l, ir_gep_const(&l->b, ptr, OFF_INST_FIELDS + 8 * idx));
}

static IrVal field_load(L *l, IrVal obj, int idx) {
    IrVal slot = field_slot(l, obj, idx);
    return emit_inst(l, ir_load(&l->b, slot, IR_T_I64, 8));
}

static void field_store(L *l, IrVal obj, int idx, IrVal val) {
    IrVal slot = field_slot(l, obj, idx);
    ir_store(&l->b, slot, val, 8);
}

static IrVal static_owner_value(L *l, Node *member, IrVal obj) {
    Node *o = member->as.member.object;
    if (o && o->kind == N_THIS) return obj;
    ClassDecl *owner = member->as.member.owner;
    if (owner && owner->isNative && owner->nativeGlobal)
        return extern_global_load(l, owner->nativeGlobal);
    IrVal addr = class_global_addr(l, owner);
    return emit_inst(l, ir_load(&l->b, addr, IR_T_I64, 8));
}

// A member access inspects the value without letting the buffer escape, so a
// string variable with amortised appending is not frozen for it: `s.length` in
// a loop must not turn every `s += x` into a fresh allocation.
static IrVal emit_readonly_object(L *l, Node *o) {
    if (o && o->kind == N_NAME && o->as.name.sym && o->as.name.sym->strAppend) {
        Sym *s = o->as.name.sym;
        Var *v = var_find(l, s->id);
        if (v && !v->is_cell) return var_read(l, v);
    }
    return as_type(l, emit_expr(l, o), ast_type(o), IR_T_I64);
}

static IrVal emit_expr(L *l, Node *n) {
    if (!n) return IR_NOVAL;
    switch (n->kind) {
        case N_NUM: {
            if (n->as.num.isWord) {
                IrVal bits = emit_inst(l, ir_const_int(&l->b, IR_T_I64,
                                                       (int64_t)n->as.num.uval));
                IrType pt[1] = {IR_T_I64};
                return rt_call(l, "tandem_word_from_u64", IR_T_I64, pt, &bits, 1);
            }
            if (l->std_tier) {
                double d = 0;
                if (!const_num(n, &d)) d = n->as.num.value;
                uint64_t bits = 0;
                memcpy(&bits, &d, 8);
                return emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)bits));
            }
            if (ast_type(n) == IR_T_F64)
                return emit_inst(l, ir_const_f64(&l->b, n->as.num.value));
            return emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)n->as.num.value));
        }
        case N_BOOL:
            if (l->std_tier)
                return emit_inst(l, ir_const_int(&l->b, IR_T_I64,
                                                 n->as.boolean.value ? (int64_t)V_TRUE_V
                                                                     : (int64_t)V_FALSE_V));
            return emit_inst(l, ir_const_bool(&l->b, n->as.boolean.value));
        case N_NULL:
            if (l->std_tier)
                return emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_NULL_V));
            return emit_inst(l, ir_const_int(&l->b, IR_T_I64, 0));
        case N_UNDEF:
            if (l->std_tier)
                return emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
            return emit_inst(l, ir_const_int(&l->b, IR_T_I64, 0));
        case N_STR: {
            if (!l->std_tier) {
                compile_error(n->line, n->col, "a string needs the std tier");
                return IR_NOVAL;
            }
            return emit_string_literal(l, n->as.str.value, n->as.str.len);
        }
        case N_NAME: {
            Sym *s = n->as.name.sym;
            if (!s) return IR_NOVAL;
            if (l->std_tier && !l->runtime_module && s->kind == SYM_MODULE && s->module) {
                char nm[32];
                snprintf(nm, sizeof nm, "ns_%d", s->module->id);
                IrVal addr = emit_inst(l, ir_global_addr(&l->b, ir_strdup(l->mod, nm)));
                return emit_inst(l, ir_load(&l->b, addr, IR_T_I64, 8));
            }
            if (l->std_tier && s->kind == SYM_BUILTIN) {
                IrVal id = i32_const(l, s->builtinId);
                IrType pt[1] = {IR_T_I32};
                return rt_call(l, "tandem_builtin", IR_T_I64, pt, &id, 1);
            }
            if (l->std_tier && s->kind == SYM_HOST) {
                if (s->hostName && (strcmp(s->hostName, "argv") == 0 ||
                                    strcmp(s->hostName, "Map") == 0 ||
                                    strcmp(s->hostName, "Set") == 0 ||
                                    strcmp(s->hostName, "URLSearchParams") == 0)) {
                    const char *gn = strcmp(s->hostName, "argv") == 0
                        ? "tandem_argv_value"
                        : strcmp(s->hostName, "Map") == 0 ? "tandem_Map_class"
                        : strcmp(s->hostName, "Set") == 0 ? "tandem_Set_class"
                                                          : "tandem_Params_class";
                    return extern_global_load(l, gn);
                }
                const HostInfo *h = host_info(s->hostName);
                uint64_t imm = TAG_IMM_V | (uint64_t)(h ? h->id : 0);
                return emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)imm));
            }
            if (l->std_tier && s->kind == SYM_CLASS && s->cls && s->cls->isNative &&
                s->cls->nativeGlobal)
                return extern_global_load(l, s->cls->nativeGlobal);
            Var *v = var_find(l, s->id);
            if (!v && l->std_tier && s->kind == SYM_CLASS && s->cls) {
                IrVal addr = class_global_addr(l, s->cls);
                return emit_inst(l, ir_load(&l->b, addr, IR_T_I64, 8));
            }
            if (!v) {
                if (l->std_tier && (s->kind == SYM_FN || s->constFn)) {
                    FnNode *vf = s->constFn ? s->constFn : s->fn;
                    if (vf) return emit_closure_value(l, vf);
                }
                if (l->std_tier && init_of(l, s->id)) {
                    // A name with no storage yet: fold its initialiser.
                    const char *cs;
                    size_t cl;
                    if (const_str(l, n, &cs, &cl)) return emit_string_literal(l, cs, cl);
                    double d;
                    if (const_num(init_of(l, s->id), &d)) {
                        uint64_t bits = 0;
                        memcpy(&bits, &d, 8);
                        return emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)bits));
                    }
                }
                compile_error(n->line, n->col, "'%s' has no storage in the own backend", s->name);
                return IR_NOVAL;
            }
            IrVal rv = var_read(l, v);
            if (s->strAppend) freeze_owned_string(l, rv);
            return rv;
        }
        case N_BINARY: {
            BinOp op = n->as.binary.op;
            if (l->std_tier) {
                Ty *wlt = n->as.binary.left->t ? n->as.binary.left->t : NULL;
                Ty *wrt = n->as.binary.right->t ? n->as.binary.right->t : NULL;
                if (wlt && wrt && wlt->k == TY_WORD && wrt->k == TY_WORD) {
                    IrVal wa = emit_expr(l, n->as.binary.left);
                    IrVal wb = emit_expr(l, n->as.binary.right);
                    if (op == OP_EQ || op == OP_NE || op == OP_SEQ || op == OP_SNE) {
                        IrVal a[2] = {wa, wb};
                        IrType pt[2] = {IR_T_I64, IR_T_I64};
                        IrVal eq = rt_call(l, "tandem_word_eq", IR_T_I1, pt, a, 2);
                        if (op == OP_NE || op == OP_SNE) {
                            IrVal one = emit_inst(l, ir_const_bool(&l->b, true));
                            eq = emit_inst(l, ir_bin(&l->b, IR_XOR, eq, one));
                        }
                        return box_bool(l, eq);
                    }
                    if (op == OP_LT || op == OP_GT || op == OP_LE || op == OP_GE) {
                        IrVal a[2] = {wa, wb};
                        IrType pt[2] = {IR_T_I64, IR_T_I64};
                        IrVal c = rt_call(l, "tandem_word_cmp", IR_T_I32, pt, a, 2);
                        IrVal zero = emit_inst(l, ir_const_int(&l->b, IR_T_I32, 0));
                        IrPred pr = op == OP_LT ? IR_ICMP_SLT : op == OP_GT ? IR_ICMP_SGT
                                   : op == OP_LE ? IR_ICMP_SLE : IR_ICMP_SGE;
                        IrVal cmp = emit_inst(l, ir_icmp(&l->b, pr, c, zero));
                        return box_bool(l, cmp);
                    }
                    const char *name =
                        op == OP_ADD   ? "tandem_word_add"
                        : op == OP_SUB ? "tandem_word_sub"
                        : op == OP_MUL ? "tandem_word_mul"
                        : op == OP_DIV ? "tandem_word_div"
                        : op == OP_MOD ? "tandem_word_mod"
                        : op == OP_BAND ? "tandem_word_and"
                        : op == OP_BOR  ? "tandem_word_or"
                        : op == OP_BXOR ? "tandem_word_xor"
                        : op == OP_SHL  ? "tandem_word_shl"
                        : op == OP_SHR || op == OP_USHR ? "tandem_word_shr"
                                        : NULL;
                    if (name) {
                        if (op == OP_DIV || op == OP_MOD) {
                            IrVal a[4] = {wa, wb, i32_const(l, n->line),
                                          i32_const(l, n->col)};
                            IrType pt[4] = {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32};
                            return rt_call(l, name, IR_T_I64, pt, a, 4);
                        }
                        IrVal a[2] = {wa, wb};
                        IrType pt[2] = {IR_T_I64, IR_T_I64};
                        return rt_call(l, name, IR_T_I64, pt, a, 2);
                    }
                }
                // Compile-time constant arithmetic and string concatenation.
                const char *cs;
                size_t cl;
                if (op == OP_ADD && const_str(l, n, &cs, &cl))
                    return emit_string_literal(l, cs, cl);
                double d;
                if (const_num(n, &d)) {
                    uint64_t bits = 0;
                    memcpy(&bits, &d, 8);
                    return emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)bits));
                }
                IrVal la = emit_expr(l, n->as.binary.left);
                IrVal lb = emit_expr(l, n->as.binary.right);
                la = as_type(l, la, ast_type(n->as.binary.left), IR_T_I64);
                lb = as_type(l, lb, ast_type(n->as.binary.right), IR_T_I64);
                Ty *lt = n->as.binary.left->t;
                Ty *rt = n->as.binary.right->t;
                if (op == OP_ADD && ((lt && lt->k == TY_STRING) ||
                                     (rt && rt->k == TY_STRING))) {
                    const char *fn = "tandem_str_concat";
                    if (lt && lt->k == TY_STRING && rt && rt->k == TY_NUMBER)
                        fn = "tandem_str_concat_text_num";
                    else if (lt && lt->k == TY_NUMBER && rt && rt->k == TY_STRING)
                        fn = "tandem_str_concat_num_text";
                    IrVal a2[2] = {la, lb};
                    IrType pt[2] = {IR_T_I64, IR_T_I64};
                    return rt_call(l, fn, IR_T_I64, pt, a2, 2);
                }
                return emit_std_binary(l, n, op, la, lb);
            }
            IrVal a = emit_expr(l, n->as.binary.left);
            IrVal b = emit_expr(l, n->as.binary.right);
            IrType at = ast_type(n->as.binary.left), bt = ast_type(n->as.binary.right);
            bool cmp = op == OP_LT || op == OP_GT || op == OP_LE || op == OP_GE ||
                       op == OP_EQ || op == OP_NE || op == OP_SEQ || op == OP_SNE;
            if (cmp) {
                IrType common = (at == IR_T_F64 || bt == IR_T_F64) ? IR_T_F64 : IR_T_I64;
                if (at == IR_T_I1 && bt == IR_T_I1 && (op == OP_EQ || op == OP_NE))
                    common = IR_T_I1;
                a = as_type(l, a, at, common);
                b = as_type(l, b, bt, common);
                if (common == IR_T_F64) {
                    IrPred p = op == OP_LT ? IR_FCMP_OLT : op == OP_GT ? IR_FCMP_OGT
                               : op == OP_LE ? IR_FCMP_OLE : op == OP_GE ? IR_FCMP_OGE
                               : (op == OP_NE || op == OP_SNE) ? IR_FCMP_ONE : IR_FCMP_OEQ;
                    return emit_inst(l, ir_fcmp(&l->b, p, a, b));
                }
                IrPred p = op == OP_LT ? IR_ICMP_SLT : op == OP_GT ? IR_ICMP_SGT
                           : op == OP_LE ? IR_ICMP_SLE : op == OP_GE ? IR_ICMP_SGE
                           : (op == OP_NE || op == OP_SNE) ? IR_ICMP_NE : IR_ICMP_EQ;
                return emit_inst(l, ir_icmp(&l->b, p, a, b));
            }
            IrType res = (at == IR_T_F64 || bt == IR_T_F64) ? IR_T_F64 : IR_T_I64;
            a = as_type(l, a, at, res);
            b = as_type(l, b, bt, res);
            IrOp iop;
            switch (op) {
                case OP_ADD: iop = res == IR_T_F64 ? IR_FADD : IR_ADD; break;
                case OP_SUB: iop = res == IR_T_F64 ? IR_FSUB : IR_SUB; break;
                case OP_MUL: iop = res == IR_T_F64 ? IR_FMUL : IR_MUL; break;
                case OP_DIV: iop = res == IR_T_F64 ? IR_FDIV : IR_SDIV; break;
                case OP_MOD: iop = res == IR_T_F64 ? IR_FREM : IR_SREM; break;
                case OP_BAND: iop = IR_AND; break;
                case OP_BOR: iop = IR_OR; break;
                case OP_BXOR: iop = IR_XOR; break;
                case OP_SHL: iop = IR_SHL; break;
                case OP_SHR: iop = IR_ASHR; break;
                case OP_USHR: iop = IR_LSHR; break;
                default:
                    compile_error(n->line, n->col, "the own backend does not lower this operator");
                    return IR_NOVAL;
            }
            if (res == IR_T_F64) return emit_inst(l, ir_bin(&l->b, iop, a, b));
            return emit_inst(l, ir_bin(&l->b, iop, a, b));
        }
        case N_UNARY: {
            UnOp op = n->as.unary.op;
            if (op == OP_INC || op == OP_DEC) {
                Node *t = n->as.unary.arg;
                if (t->kind != N_NAME) {
                    compile_error(n->line, n->col, "unsupported increment target");
                    return IR_NOVAL;
                }
                Sym *s = t->as.name.sym;
                Var *v = var_find(l, s->id);
                if (!v) { compile_error(n->line, n->col, "no storage for increment"); return IR_NOVAL; }
                IrVal old = var_read(l, v);
                if (l->std_tier) {
                    double d = 1.0;
                    uint64_t bits = 0;
                    memcpy(&bits, &d, 8);
                    IrVal delta = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)bits));
                    IrVal a[4] = {old, delta, i32_const(l, n->line), i32_const(l, n->col)};
                    IrType pt[4] = {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32};
                    IrVal nv = rt_call(l, op == OP_INC ? "tandem_add" : "tandem_sub",
                                       IR_T_I64, pt, a, 4);
                    var_write(l, v, nv);
                    return nv;
                }
                IrType it = (l->std_tier || v->ty == IR_T_I1) ? IR_T_I64 : v->ty;
                IrVal o = as_type(l, old, v->ty, it);
                IrVal one = emit_inst(l, ir_const_int(&l->b, it, 1));
                IrVal nv = emit_inst(l, ir_bin(&l->b, op == OP_INC ? IR_ADD : IR_SUB, o, one));
                ir_store(&l->b, v->ptr, nv, 8);
                return old;
            }
            if (l->std_tier) {
                if (op == OP_NOT) {
                    IrVal raw = emit_expr(l, n->as.unary.arg);
                    IrVal c = truthy_val(l, raw);
                    IrVal one = emit_inst(l, ir_const_bool(&l->b, true));
                    IrVal inv = emit_inst(l, ir_bin(&l->b, IR_XOR, c, one));
                    return box_bool(l, inv);
                }
                if (op == OP_TYPEOF) {
                    IrVal raw = as_type(l, emit_expr(l, n->as.unary.arg),
                                        ast_type(n->as.unary.arg), IR_T_I64);
                    IrType p1[1] = {IR_T_I64};
                    return rt_call(l, "tandem_typeof", IR_T_I64, p1, &raw, 1);
                }
                if (op == OP_BNOT) {
                    IrVal raw = as_type(l, emit_expr(l, n->as.unary.arg),
                                        ast_type(n->as.unary.arg), IR_T_I64);
                    IrType p1[1] = {IR_T_I64};
                    return rt_call(l, "tandem_bnot", IR_T_I64, p1, &raw, 1);
                }
                if (op == OP_DELETE) {
                    Node *t = n->as.unary.arg;
                    if (t->kind == N_MEMBER) {
                        IrVal ov = as_type(l, emit_expr(l, t->as.member.object),
                                           ast_type(t->as.member.object), IR_T_I64);
                        IrVal args[4] = {ov, cstring_ptr(l, t->as.member.prop ? t->as.member.prop : ""),
                                         i32_const(l, n->line), i32_const(l, n->col)};
                        IrType pt[4] = {IR_T_I64, IR_T_PTR, IR_T_I32, IR_T_I32};
                        return rt_call(l, "tandem_delete_member", IR_T_I64, pt, args, 4);
                    }
                    if (t->kind == N_INDEX) {
                        IrVal ov = as_type(l, emit_expr(l, t->as.index.object),
                                           ast_type(t->as.index.object), IR_T_I64);
                        IrVal iv = as_type(l, emit_expr(l, t->as.index.index),
                                           ast_type(t->as.index.index), IR_T_I64);
                        IrVal args[4] = {ov, iv, i32_const(l, n->line), i32_const(l, n->col)};
                        IrType pt[4] = {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32};
                        return rt_call(l, "tandem_delete_index", IR_T_I64, pt, args, 4);
                    }
                }
                if (op == OP_NEG) {
                    IrVal raw = as_type(l, emit_expr(l, n->as.unary.arg),
                                        ast_type(n->as.unary.arg), IR_T_I64);
                    IrVal d = emit_inst(l, ir_bitcast(&l->b, raw, IR_T_F64));
                    IrVal nd = emit_inst(l, ir_unary(&l->b, IR_FNEG, d));
                    return emit_inst(l, ir_bitcast(&l->b, nd, IR_T_I64));
                }
            }
            IrVal a = emit_expr(l, n->as.unary.arg);
            IrType at = ast_type(n->as.unary.arg);
            if (op == OP_NOT) {
                if (l->std_tier) {
                    // truthiness of a Value is not needed for hello
                }
                IrVal c = as_type(l, a, at, IR_T_I1);
                IrVal one = emit_inst(l, ir_const_bool(&l->b, true));
                return emit_inst(l, ir_bin(&l->b, IR_XOR, c, one));
            }
            if (op == OP_NEG) {
                IrVal z = emit_inst(l, ir_const_int(&l->b, IR_T_I64, 0));
                IrVal av = as_type(l, a, at, IR_T_I64);
                return emit_inst(l, ir_bin(&l->b, IR_SUB, z, av));
            }
            if (op == OP_BNOT) {
                IrVal av = as_type(l, a, at, IR_T_I64);
                IrVal m1 = emit_inst(l, ir_const_int(&l->b, IR_T_I64, -1));
                return emit_inst(l, ir_bin(&l->b, IR_XOR, av, m1));
            }
            compile_error(n->line, n->col, "unsupported unary operator in the own backend");
            return IR_NOVAL;
        }
        case N_POSTFIX: {
            Node *t = n->as.postfix.arg;
            if (l->std_tier && t->kind == N_MEMBER) {
                IrVal ov = as_type(l, emit_expr(l, t->as.member.object),
                                   ast_type(t->as.member.object), IR_T_I64);
                IrVal old;
                if (t->as.member.memberKind == MK_FIELD) {
                    old = field_load(l, ov, t->as.member.fieldIndex);
                } else {
                    const char *prop = t->as.member.prop ? t->as.member.prop : "";
                    IrVal ga[4] = {ov, cstring_ptr(l, prop), i32_const(l, t->line), i32_const(l, t->col)};
                    IrType gp[4] = {IR_T_I64, IR_T_PTR, IR_T_I32, IR_T_I32};
                    old = rt_call(l, "tandem_member_get", IR_T_I64, gp, ga, 4);
                }
                double d = 1.0;
                uint64_t bits = 0;
                memcpy(&bits, &d, 8);
                IrVal delta = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)bits));
                IrVal ba[4] = {old, delta, i32_const(l, n->line), i32_const(l, n->col)};
                IrType bp[4] = {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32};
                IrVal nv = rt_call(l, n->as.postfix.op == OP_INC ? "tandem_add" : "tandem_sub",
                                   IR_T_I64, bp, ba, 4);
                if (t->as.member.memberKind == MK_FIELD) {
                    field_store(l, ov, t->as.member.fieldIndex, nv);
                } else if (t->as.member.memberKind == MK_STATIC_FIELD) {
                    IrVal owner = static_owner_value(l, t, ov);
                    IrVal a3[3] = {owner, i32_const(l, t->as.member.fieldIndex), nv};
                    IrType p3[3] = {IR_T_I64, IR_T_I32, IR_T_I64};
                    rt_call_void(l, "tandem_class_static_set", p3, a3, 3);
                } else {
                    const char *prop = t->as.member.prop ? t->as.member.prop : "";
                    IrVal sa[5] = {ov, cstring_ptr(l, prop), nv, i32_const(l, t->line), i32_const(l, t->col)};
                    IrType sp[5] = {IR_T_I64, IR_T_PTR, IR_T_I64, IR_T_I32, IR_T_I32};
                    rt_call_void(l, "tandem_obj_set", sp, sa, 5);
                }
                return old;
            }
            if (l->std_tier && t->kind == N_INDEX) {
                IrVal ov = as_type(l, emit_expr(l, t->as.index.object),
                                   ast_type(t->as.index.object), IR_T_I64);
                IrVal iv = as_type(l, emit_expr(l, t->as.index.index),
                                   ast_type(t->as.index.index), IR_T_I64);
                IrVal ga[4] = {ov, iv, i32_const(l, t->line), i32_const(l, t->col)};
                IrType gp[4] = {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32};
                IrVal old = rt_call(l, "tandem_index_get", IR_T_I64, gp, ga, 4);
                double d = 1.0;
                uint64_t bits = 0;
                memcpy(&bits, &d, 8);
                IrVal delta = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)bits));
                IrVal ba[4] = {old, delta, i32_const(l, n->line), i32_const(l, n->col)};
                IrType bp[4] = {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32};
                IrVal nv = rt_call(l, n->as.postfix.op == OP_INC ? "tandem_add" : "tandem_sub",
                                   IR_T_I64, bp, ba, 4);
                IrVal sa[5] = {ov, iv, nv, i32_const(l, t->line), i32_const(l, t->col)};
                IrType sp[5] = {IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32};
                rt_call_void(l, "tandem_index_set", sp, sa, 5);
                return old;
            }
            Sym *s = t->as.name.sym;
            Var *v = var_find(l, s->id);
            if (!v) { compile_error(n->line, n->col, "no storage for postfix"); return IR_NOVAL; }
            IrVal old = var_read(l, v);
            if (l->std_tier) {
                double d = 1.0;
                uint64_t bits = 0;
                memcpy(&bits, &d, 8);
                IrVal delta = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)bits));
                IrVal a[4] = {old, delta, i32_const(l, n->line), i32_const(l, n->col)};
                IrType pt[4] = {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32};
                IrVal nv = rt_call(l, n->as.postfix.op == OP_INC ? "tandem_add" : "tandem_sub",
                                   IR_T_I64, pt, a, 4);
                var_write(l, v, nv);
                return old;
            }
            IrType it = (l->std_tier || v->ty == IR_T_I1) ? IR_T_I64 : v->ty;
            IrVal o = as_type(l, old, v->ty, it);
            IrVal one = emit_inst(l, ir_const_int(&l->b, it, 1));
            IrVal nv = emit_inst(l, ir_bin(&l->b,
                                           n->as.postfix.op == OP_INC ? IR_ADD : IR_SUB,
                                           o, one));
            ir_store(&l->b, v->ptr, nv, 8);
            return old;
        }
        case N_ASSIGN: {
            Node *t = n->as.assign.target;
            if (t->kind == N_NAME) {
                Sym *s = t->as.name.sym;
                Var *v = var_find(l, s->id);
                if (!v) { compile_error(n->line, n->col, "no storage for '%s'", s->name); return IR_NOVAL; }
                if (l->std_tier && s->strAppend && !v->is_cell && is_self_append(n)) {
                    Node *add = n->as.assign.value->as.binary.right;
                    IrVal rhs = as_type(l, emit_expr(l, add), ast_type(add), IR_T_I64);
                    IrType pt[2] = {IR_T_PTR, IR_T_I64};
                    IrVal args[2] = {v->ptr, rhs};
                    return rt_call(l, "tandem_str_append", IR_T_I64, pt, args, 2);
                }
                IrVal val = emit_expr(l, n->as.assign.value);
                IrType vt = ast_type(n->as.assign.value);
                IrVal conv = as_type(l, val, vt, v->ty);
                var_write(l, v, conv);
                return conv;
            }
            if (l->std_tier && t->kind == N_INDEX) {
                IrVal ov = as_type(l, emit_expr(l, t->as.index.object),
                                   ast_type(t->as.index.object), IR_T_I64);
                IrVal iv = as_type(l, emit_expr(l, t->as.index.index),
                                   ast_type(t->as.index.index), IR_T_I64);
                IrVal val = as_type(l, emit_expr(l, n->as.assign.value),
                                    ast_type(n->as.assign.value), IR_T_I64);
                IrVal args[5] = {ov, iv, val, i32_const(l, n->line), i32_const(l, n->col)};
                IrType pt[5] = {IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32};
                rt_call_void(l, "tandem_index_set", pt, args, 5);
                return val;
            }
            if (l->std_tier && t->kind == N_MEMBER) {
                IrVal ov = as_type(l, emit_expr(l, t->as.member.object),
                                   ast_type(t->as.member.object), IR_T_I64);
                IrVal val = as_type(l, emit_expr(l, n->as.assign.value),
                                    ast_type(n->as.assign.value), IR_T_I64);
                if (t->as.member.memberKind == MK_FIELD) {
                    field_store(l, ov, t->as.member.fieldIndex, val);
                    return val;
                }
                if (t->as.member.memberKind == MK_STATIC_FIELD) {
                    IrVal owner = static_owner_value(l, t, ov);
                    IrVal a3[3] = {owner, i32_const(l, t->as.member.fieldIndex), val};
                    IrType p3[3] = {IR_T_I64, IR_T_I32, IR_T_I64};
                    rt_call_void(l, "tandem_class_static_set", p3, a3, 3);
                    return val;
                }
                IrVal args[5] = {ov, cstring_ptr(l, t->as.member.prop ? t->as.member.prop : ""),
                                 val, i32_const(l, n->line), i32_const(l, n->col)};
                IrType pt[5] = {IR_T_I64, IR_T_PTR, IR_T_I64, IR_T_I32, IR_T_I32};
                rt_call_void(l, "tandem_obj_set", pt, args, 5);
                return val;
            }
            compile_error(n->line, n->col, "unsupported assignment target in the own backend");
            return IR_NOVAL;
        }
        case N_TERNARY: {
            IrVal c = as_type(l, emit_expr(l, n->as.ternary.cond),
                              ast_type(n->as.ternary.cond), IR_T_I1);
            IrBlock *bt = ir_block_new(l->f, NULL);
            IrBlock *be = ir_block_new(l->f, NULL);
            IrBlock *bend = ir_block_new(l->f, NULL);
            ir_condbr(&l->b, c, bt, be);
            l->terminated = true;
            ir_builder_at(&l->b, bt);
            l->terminated = false;
            IrVal tv = emit_expr(l, n->as.ternary.then);
            IrBlock *tend = l->b.block;
            if (!l->terminated) ir_br(&l->b, bend);
            l->terminated = true;
            ir_builder_at(&l->b, be);
            l->terminated = false;
            IrVal fv = emit_expr(l, n->as.ternary.els);
            IrBlock *fend = l->b.block;
            if (!l->terminated) ir_br(&l->b, bend);
            l->terminated = true;
            ir_builder_at(&l->b, bend);
            l->terminated = false;
            IrType pt = l->std_tier ? IR_T_I64 : ast_type(n);
            IrInst *phi = ir_phi(&l->b, pt);
            ir_phi_add(phi, tv, tend);
            ir_phi_add(phi, fv, fend);
            return phi ? phi->id : IR_NOVAL;
        }
        case N_LOGICAL: {
            IrVal av = as_type(l, emit_expr(l, n->as.logical.left),
                               ast_type(n->as.logical.left), IR_T_I64);
            if (!l->std_tier) {
                IrVal bv = as_type(l, emit_expr(l, n->as.logical.right),
                                   ast_type(n->as.logical.right), IR_T_I64);
                IrType t = ast_type(n);
                IrOp op = n->as.logical.op == OP_AND ? IR_AND : IR_OR;
                return emit_inst(l, ir_bin(&l->b, op, av, bv));
            }
            IrBlock *rhs = ir_block_new(l->f, NULL);
            IrBlock *bend = ir_block_new(l->f, NULL);
            if (n->as.logical.op == OP_NULLISH) {
                IrVal nullv = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_NULL_V));
                IrVal undefv = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
                IrVal cn = emit_inst(l, ir_icmp(&l->b, IR_ICMP_EQ, av, nullv));
                IrVal cu = emit_inst(l, ir_icmp(&l->b, IR_ICMP_EQ, av, undefv));
                IrVal cuu = emit_inst(l, ir_bin(&l->b, IR_OR,
                                                emit_inst(l, ir_conv(&l->b, IR_ZEXT, cn, IR_T_I64)),
                                                emit_inst(l, ir_conv(&l->b, IR_ZEXT, cu, IR_T_I64))));
                IrVal nz = emit_inst(l, ir_icmp(&l->b, IR_ICMP_NE, cuu,
                                                emit_inst(l, ir_const_int(&l->b, IR_T_I64, 0))));
                ir_condbr(&l->b, nz, rhs, bend);
            } else {
                IrVal cond = truthy_val(l, av);
                if (n->as.logical.op == OP_AND) ir_condbr(&l->b, cond, rhs, bend);
                else ir_condbr(&l->b, cond, bend, rhs);
            }
            IrBlock *lend = l->b.block;
            l->terminated = true;
            ir_builder_at(&l->b, rhs);
            l->terminated = false;
            IrVal bv = as_type(l, emit_expr(l, n->as.logical.right),
                               ast_type(n->as.logical.right), IR_T_I64);
            IrBlock *rend = l->b.block;
            if (!l->terminated) ir_br(&l->b, bend);
            l->terminated = true;
            ir_builder_at(&l->b, bend);
            l->terminated = false;
            IrInst *phi = ir_phi(&l->b, IR_T_I64);
            ir_phi_add(phi, av, lend);
            ir_phi_add(phi, bv, rend);
            return phi ? phi->id : IR_NOVAL;
        }
        case N_MEMBER: {
            Node *obj = n->as.member.object;
            if (l->std_tier && n->as.member.memberKind == MK_FIELD) {
                IrVal ov = emit_readonly_object(l, obj);
                if (n->as.member.optional) emit_chain_check(l, ov);
                return field_load(l, ov, n->as.member.fieldIndex);
            }
            if (l->std_tier && n->as.member.memberKind == MK_STATIC_FIELD) {
                IrVal ov = emit_readonly_object(l, obj);
                if (n->as.member.optional) emit_chain_check(l, ov);
                IrVal owner = static_owner_value(l, n, ov);
                IrVal a2[2] = {owner, i32_const(l, n->as.member.fieldIndex)};
                IrType p2[2] = {IR_T_I64, IR_T_I32};
                return rt_call(l, "tandem_class_static_get", IR_T_I64, p2, a2, 2);
            }
            if (n->as.member.memberKind == MK_LENGTH) {
                const char *cs;
                size_t cl;
                if (const_str(l, obj, &cs, &cl)) {
                    double d = (double)utf8_cp_len(cs, cl);
                    if (l->std_tier) {
                        uint64_t bits = 0;
                        memcpy(&bits, &d, 8);
                        return emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)bits));
                    }
                    return emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)d));
                }
                if (l->std_tier) {
                    Node *o = n->as.member.object;
                    IrVal ov = emit_readonly_object(l, o);
                    if (n->as.member.lengthOf == 3) {
                        IrVal args[3] = {ov, i32_const(l, n->line),
                                         i32_const(l, n->col)};
                        IrType pt[3] = {IR_T_I64, IR_T_I32, IR_T_I32};
                        return rt_call(l, "tandem_buffer_length", IR_T_I64, pt, args,
                                       3);
                    }
                    IrVal args[4] = {ov, cstring_ptr(l, n->as.member.prop ? n->as.member.prop : ""),
                                     i32_const(l, n->line), i32_const(l, n->col)};
                    IrType pt[4] = {IR_T_I64, IR_T_PTR, IR_T_I32, IR_T_I32};
                    return rt_call(l, (n->as.member.optional || n->as.member.mayBeMissing)
                                            ? "tandem_member_get_optional"
                                            : "tandem_member_get",
                                   IR_T_I64, pt, args, 4);
                }
                compile_error(n->line, n->col, "the own backend only folds .length on a literal string");
                return IR_NOVAL;
            }
            if (l->std_tier) {
                if (n->as.member.memberKind == MK_GETTER && n->as.member.fn &&
                    n->as.member.fn->isStatic) {
                    IrVal fnv = emit_closure_value(l, n->as.member.fn);
                    IrVal argv = emit_inst(l, ir_const_null(&l->b));
                    IrVal args[5] = {fnv, i32_const(l, 0), argv,
                                     i32_const(l, n->line), i32_const(l, n->col)};
                    IrType pt[5] = {IR_T_I64, IR_T_I32, IR_T_PTR, IR_T_I32, IR_T_I32};
                    return rt_call(l, "tandem_call", IR_T_I64, pt, args, 5);
                }
                Node *o = n->as.member.object;
                IrVal ov = emit_readonly_object(l, o);
                if (n->as.member.optional) emit_chain_check(l, ov);
                IrVal args[4] = {ov, cstring_ptr(l, n->as.member.prop ? n->as.member.prop : ""),
                                 i32_const(l, n->line), i32_const(l, n->col)};
                IrType pt[4] = {IR_T_I64, IR_T_PTR, IR_T_I32, IR_T_I32};
                return rt_call(l, (n->as.member.optional || n->as.member.mayBeMissing)
                                        ? "tandem_member_get_optional"
                                        : "tandem_member_get",
                               IR_T_I64, pt, args, 4);
            }
            compile_error(n->line, n->col, "the own backend does not lower this member access yet");
            return IR_NOVAL;
        }
        case N_INDEX: {
            Node *obj = n->as.index.object;
            if (l->std_tier) {
                IrVal ov = as_type(l, emit_expr(l, obj), ast_type(obj), IR_T_I64);
                if (n->as.index.optional) emit_chain_check(l, ov);
                Node *idx = n->as.index.index;
                IrVal iv = as_type(l, emit_expr(l, idx), ast_type(idx), IR_T_I64);
                IrVal args[4] = {ov, iv, i32_const(l, n->line), i32_const(l, n->col)};
                IrType pt[4] = {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32};
                return rt_call(l, "tandem_index_get", IR_T_I64, pt, args, 4);
            }
            compile_error(n->line, n->col, "unsupported index in the own backend");
            return IR_NOVAL;
        }
        case N_ARRAY: {
            if (!l->std_tier) {
                compile_error(n->line, n->col, "this expression is not lowered by the own backend yet");
                return IR_NOVAL;
            }
            NodeVec *items = &n->as.block.items;
            int cap = items->len > 4 ? items->len : 4;
            IrVal capv = emit_inst(l, ir_const_int(&l->b, IR_T_I64, cap));
            IrType p1[1] = {IR_T_I64};
            IrVal arr = rt_call(l, "tandem_array_new", IR_T_I64, p1, &capv, 1);
            for (int k = 0; k < items->len; k++) {
                Node *el = items->data[k];
                if (el->kind == N_SPREAD) {
                    Node *src = el->as.spread.arg;
                    IrVal sv = as_type(l, emit_expr(l, src), ast_type(src), IR_T_I64);
                    IrVal a3[3] = {sv, i32_const(l, el->line), i32_const(l, el->col)};
                    IrType p3[3] = {IR_T_I64, IR_T_I32, IR_T_I32};
                    IrVal itstate = rt_call(l, "tandem_iter_begin", IR_T_I64, p3, a3, 3);
                    IrBlock *sl = ir_block_new(l->f, NULL);
                    IrBlock *sb = ir_block_new(l->f, NULL);
                    IrBlock *sd = ir_block_new(l->f, NULL);
                    ir_br(&l->b, sl);
                    l->terminated = true;
                    ir_builder_at(&l->b, sl);
                    l->terminated = false;
                    IrType p1[1] = {IR_T_I64};
                    IrVal itv = rt_call(l, "tandem_iter_step", IR_T_I64, p1, &itstate, 1);
                    IrVal dn = rt_call(l, "tandem_iter_done", IR_T_I1, p1, &itstate, 1);
                    ir_condbr(&l->b, dn, sd, sb);
                    l->terminated = true;
                    ir_builder_at(&l->b, sb);
                    l->terminated = false;
                    IrVal pa[2] = {arr, itv};
                    IrType pp[2] = {IR_T_I64, IR_T_I64};
                    rt_call_void(l, "tandem_array_push", pp, pa, 2);
                    ir_br(&l->b, sl);
                    l->terminated = true;
                    ir_builder_at(&l->b, sd);
                    l->terminated = false;
                    continue;
                }
                IrVal v = as_type(l, emit_expr(l, el), ast_type(el), IR_T_I64);
                IrVal args[2] = {arr, v};
                IrType p2[2] = {IR_T_I64, IR_T_I64};
                rt_call_void(l, "tandem_array_push", p2, args, 2);
            }
            return arr;
        }
        case N_OBJECT: {
            if (!l->std_tier) {
                compile_error(n->line, n->col, "this expression is not lowered by the own backend yet");
                return IR_NOVAL;
            }
            IrVal obj = rt_call(l, "tandem_objmap_new", IR_T_I64, NULL, NULL, 0);
            NodeVec *vals = &n->as.objectLit.values;
            for (int k = 0; k < vals->len; k++) {
                Node *val = vals->data[k];
                if (val->kind == N_SPREAD) {
                    Node *src = val->as.spread.arg;
                    IrVal sv = as_type(l, emit_expr(l, src), ast_type(src), IR_T_I64);
                    IrVal args[4] = {obj, sv, i32_const(l, val->line),
                                     i32_const(l, val->col)};
                    IrType p4[4] = {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32};
                    rt_call_void(l, "tandem_objmap_spread", p4, args, 4);
                    continue;
                }
                IrVal v = as_type(l, emit_expr(l, val), ast_type(val), IR_T_I64);
                const char *key = n->as.objectLit.keys.data[k];
                if (!key) {
                    IrVal args[4] = {obj, v, i32_const(l, n->line), i32_const(l, n->col)};
                    IrType p4[4] = {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32};
                    rt_call_void(l, "tandem_objmap_spread", p4, args, 4);
                } else {
                    IrVal args[3] = {obj, cstring_ptr(l, key), v};
                    IrType p3[3] = {IR_T_I64, IR_T_PTR, IR_T_I64};
                    rt_call_void(l, "tandem_objmap_set", p3, args, 3);
                }
            }
            return obj;
        }
        case N_TEMPLATE: {
            if (!l->std_tier) {
                compile_error(n->line, n->col, "this expression is not lowered by the own backend yet");
                return IR_NOVAL;
            }
            NodeVec *parts = &n->as.templateLit.parts;
            IrVal acc = IR_NOVAL;
            for (int k = 0; k < parts->len; k++) {
                Node *part = parts->data[k];
                IrVal pv;
                if (part->kind == N_STR) {
                    pv = emit_string_literal(l, part->as.str.value, part->as.str.len);
                } else {
                    IrVal raw = as_type(l, emit_expr(l, part), ast_type(part), IR_T_I64);
                    IrType p1[1] = {IR_T_I64};
                    pv = rt_call(l, "tandem_str_from_value", IR_T_I64, p1, &raw, 1);
                }
                if (acc == IR_NOVAL) {
                    acc = pv;
                } else {
                    IrVal args[2] = {acc, pv};
                    IrType p2[2] = {IR_T_I64, IR_T_I64};
                    acc = rt_call(l, "tandem_str_concat", IR_T_I64, p2, args, 2);
                }
            }
            return acc == IR_NOVAL ? emit_string_literal(l, "", 0) : acc;
        }
        case N_NEW: {
            if (!l->std_tier) {
                compile_error(n->line, n->col, "this expression is not lowered by the own backend yet");
                return IR_NOVAL;
            }
            if (n->as.newExpr.builtinId) {
                IrVal vals[8];
                NodeVec *args = &n->as.newExpr.args;
                IrVal undef = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
                vals[0] = undef;
                vals[1] = i32_const(l, args->len);
                for (int k = 0; k < 6; k++) {
                    if (k < args->len) {
                        Node *a = args->data[k];
                        vals[2 + k] = as_type(l, emit_expr(l, a), ast_type(a), IR_T_I64);
                    } else {
                        vals[2 + k] = undef;
                    }
                }
                const char *nm = builtin_fn_name(n->as.newExpr.builtinId);
                if (!nm) return IR_NOVAL;
                char fnname[64];
                snprintf(fnname, sizeof fnname, "tandem_b_%s", nm);
                IrType pt[8] = {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64,
                                IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64};
                return rt_call(l, fnname, IR_T_I64, pt, vals, 8);
            }
            Node *callee = n->as.newExpr.callee;
            IrVal cv = as_type(l, emit_expr(l, callee), ast_type(callee), IR_T_I64);
            IrVal argc = IR_NOVAL;
            IrVal argv = emit_argv_ptr(l, &n->as.newExpr.args, &argc);
            IrVal args[5] = {cv, argc, argv,
                             i32_const(l, n->line), i32_const(l, n->col)};
            IrType pt[5] = {IR_T_I64, IR_T_I32, IR_T_PTR, IR_T_I32, IR_T_I32};
            return rt_call(l, "tandem_new", IR_T_I64, pt, args, 5);
        }
        case N_FN: {
            if (!l->std_tier) {
                compile_error(n->line, n->col, "this expression is not lowered by the own backend yet");
                return IR_NOVAL;
            }
            return emit_closure_value(l, n->as.fnExpr.fn);
        }
        case N_SUPER_CALL: {
            if (!l->std_tier) {
                compile_error(n->line, n->col, "this expression is not lowered by the own backend yet");
                return IR_NOVAL;
            }
            ClassDecl *cls = n->as.superCall.cls;
            if (!cls || !cls->parent) return IR_NOVAL;
            IrVal self = l->has_this ? l->this_val : 0;
            IrVal parentv = class_value(l, cls->parent);
            IrVal clsv = class_value(l, cls);
            IrVal argc = IR_NOVAL;
            IrVal argv = emit_argv_ptr(l, &n->as.superCall.args, &argc);
            IrVal a[7] = {self, parentv, clsv, argc, argv,
                          i32_const(l, n->line), i32_const(l, n->col)};
            IrType pt[7] = {IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I32,
                            IR_T_PTR, IR_T_I32, IR_T_I32};
            rt_call_void(l, "tandem_super_call", pt, a, 7);
            return emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
        }
        case N_THIS: {
            if (l->std_tier && l->has_this) return l->this_val;
            compile_error(n->line, n->col, "this expression is not lowered by the own backend yet");
            return IR_NOVAL;
        }
        case N_OPT_CHAIN: {
            IrVal slot = entry_alloca(l, 8, 8);
            ir_store(&l->b, slot, emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V)), 8);
            IrBlock *end = ir_block_new(l->f, NULL);
            int d = l->chain_depth++;
            l->chain_ends[d] = end;
            l->chain_slots[d] = slot;
            IrVal inner = emit_expr(l, n->as.optChain.expr);
            if (!l->terminated) {
                ir_store(&l->b, slot, inner, 8);
                ir_br(&l->b, end);
            }
            l->chain_depth--;
            l->terminated = true;
            ir_builder_at(&l->b, end);
            l->terminated = false;
            return emit_inst(l, ir_load(&l->b, slot, IR_T_I64, 8));
        }
        case N_BORROW:
            return emit_expr(l, n->as.borrow.expr);
        case N_INSTANCEOF: {
            if (!l->std_tier) {
                compile_error(n->line, n->col, "this expression is not lowered by the own backend yet");
                return IR_NOVAL;
            }
            Node *vn = n->as.instanceOf.value;
            Node *cn = n->as.instanceOf.clsExpr;
            IrVal v = as_type(l, emit_expr(l, vn), ast_type(vn), IR_T_I64);
            IrVal c = as_type(l, emit_expr(l, cn), ast_type(cn), IR_T_I64);
            IrVal a[2] = {v, c};
            IrType p2[2] = {IR_T_I64, IR_T_I64};
            IrVal r = rt_call(l, "tandem_instanceof", IR_T_I1, p2, a, 2);
            return box_bool(l, r);
        }
        case N_REGEX: {
            if (!l->std_tier) {
                compile_error(n->line, n->col, "this expression is not lowered by the own backend yet");
                return IR_NOVAL;
            }
            IrVal pat = emit_string_literal(l, n->as.regex.pattern, strlen(n->as.regex.pattern));
            IrVal flg = emit_string_literal(l, n->as.regex.flags, strlen(n->as.regex.flags));
            IrVal args[4] = {pat, flg, i32_const(l, n->line), i32_const(l, n->col)};
            IrType pt[4] = {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32};
            return rt_call(l, "tandem_regex_new", IR_T_I64, pt, args, 4);
        }
        case N_YIELD: {
            if (!l->std_tier) {
                compile_error(n->line, n->col, "this expression is not lowered by the own backend yet");
                return IR_NOVAL;
            }
            IrVal v = IR_NOVAL;
            if (n->as.yieldExpr.arg)
                v = as_type(l, emit_expr(l, n->as.yieldExpr.arg),
                            ast_type(n->as.yieldExpr.arg), IR_T_I64);
            else
                v = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
            if (n->as.yieldExpr.delegate) {
                IrVal args[3] = {v, i32_const(l, n->line), i32_const(l, n->col)};
                IrType pt[3] = {IR_T_I64, IR_T_I32, IR_T_I32};
                return rt_call(l, "tandem_yield_star", IR_T_I64, pt, args, 3);
            }
            IrType pt[1] = {IR_T_I64};
            return rt_call(l, "tandem_yield", IR_T_I64, pt, &v, 1);
        }
        case N_AWAIT: {
            if (!l->std_tier) {
                compile_error(n->line, n->col, "this expression is not lowered by the own backend yet");
                return IR_NOVAL;
            }
            IrVal v = as_type(l, emit_expr(l, n->as.awaitExpr.arg),
                              ast_type(n->as.awaitExpr.arg), IR_T_I64);
            IrVal args[3] = {v, i32_const(l, n->line), i32_const(l, n->col)};
            IrType pt[3] = {IR_T_I64, IR_T_I32, IR_T_I32};
            return rt_call(l, "tandem_await", IR_T_I64, pt, args, 3);
        }
        case N_PAT_ITER: {
            IrVal src = as_type(l, emit_expr(l, n->as.patIter.source),
                                ast_type(n->as.patIter.source), IR_T_I64);
            IrVal args[3] = {src, i32_const(l, n->line), i32_const(l, n->col)};
            IrType pt[3] = {IR_T_I64, IR_T_I32, IR_T_I32};
            return rt_call(l, "tandem_iter_begin", IR_T_I64, pt, args, 3);
        }
        case N_REST: {
            IrVal src = as_type(l, emit_expr(l, n->as.rest.source),
                                ast_type(n->as.rest.source), IR_T_I64);
            if (!n->as.rest.object) {
                if (n->as.rest.iter) {
                    IrVal args[3] = {src, i32_const(l, n->line), i32_const(l, n->col)};
                    IrType pt[3] = {IR_T_I64, IR_T_I32, IR_T_I32};
                    return rt_call(l, "tandem_spread", IR_T_I64, pt, args, 3);
                }
                IrVal args[2] = {src, i32_const(l, n->as.rest.from)};
                IrType pt[2] = {IR_T_I64, IR_T_I32};
                return rt_call(l, "tandem_array_rest", IR_T_I64, pt, args, 2);
            }
            IrVal obj = rt_call(l, "tandem_objmap_new", IR_T_I64, NULL, NULL, 0);
            IrVal args[4] = {obj, src, i32_const(l, n->line), i32_const(l, n->col)};
            IrType p4[4] = {IR_T_I64, IR_T_I64, IR_T_I32, IR_T_I32};
            rt_call_void(l, "tandem_objmap_spread", p4, args, 4);
            for (int i = 0; i < n->as.rest.keys.len; i++) {
                IrVal da[2] = {obj, cstring_ptr(l, n->as.rest.keys.data[i])};
                IrType dp[2] = {IR_T_I64, IR_T_PTR};
                rt_call(l, "tandem_objmap_delete", IR_T_I1, dp, da, 2);
            }
            return obj;
        }
        case N_PAT_SLOT: {
            IrVal it = as_type(l, emit_expr(l, n->as.patSlot.iter),
                               ast_type(n->as.patSlot.iter), IR_T_I64);
            IrType pt[1] = {IR_T_I64};
            return rt_call(l, "tandem_iter_step", IR_T_I64, pt, &it, 1);
        }
        case N_IMPORT_EXPR: {
            if (!l->std_tier) {
                compile_error(n->line, n->col, "this expression is not lowered by the own backend yet");
                return IR_NOVAL;
            }
            if (n->as.importExpr.target) {
                IrVal ns = ns_global_value(l, n->as.importExpr.target);
                IrType pt1[1] = {IR_T_I64};
                return rt_call(l, "tandem_promise_resolved", IR_T_I64, pt1, &ns, 1);
            }
            Node *spec = n->as.importExpr.spec;
            IrVal sv = as_type(l, emit_expr(l, spec), ast_type(spec), IR_T_I64);
            IrType sp[1] = {IR_T_I64};
            IrVal sstr = rt_call(l, "tandem_str_from_value", IR_T_I64, sp, &sv, 1);
            const char *path = n->mod && n->mod->path ? n->mod->path : ".";
            const char *slash = strrchr(path, '/');
            char *dir = slash ? strndup(path, (size_t)(slash - path))
                              : strdup(".");
            IrVal args[5] = {sstr, cstring_ptr(l, dir),
                             emit_inst(l, ir_global_addr(&l->b, "tandem_modulepaths")),
                             emit_inst(l, ir_global_addr(&l->b, "tandem_nsfns")),
                             i32_const(l, l->an->prog->modules.len)};
            IrType pt[5] = {IR_T_I64, IR_T_PTR, IR_T_PTR, IR_T_PTR, IR_T_I32};
            free(dir);
            return rt_call(l, "tandem_dynamic_import", IR_T_I64, pt, args, 5);
        }
        case N_CALL:
            return emit_call(l, n);
        case N_AS: {
            Node *src = n->as.asExpr.expr;
            Ty *want = n->as.asExpr.ann ? ann_to_ty(n->as.asExpr.ann) : NULL;
            Ty *have = src->t ? src->t : NULL;
            IrVal inner = emit_expr(l, src);
            if (want && want->k == TY_PTR && have && have->k == TY_WORD) {
                IrVal a[3] = {as_type(l, inner, ast_type(src), IR_T_I64),
                              i32_const(l, n->line), i32_const(l, n->col)};
                IrType pt[3] = {IR_T_I64, IR_T_I32, IR_T_I32};
                return rt_call(l, "tandem_word_to_ptr", IR_T_I64, pt, a, 3);
            }
            if (have && have->k == TY_PTR && want && want->k == TY_WORD) {
                IrVal a[3] = {as_type(l, inner, ast_type(src), IR_T_I64),
                              i32_const(l, n->line), i32_const(l, n->col)};
                IrType pt[3] = {IR_T_I64, IR_T_I32, IR_T_I32};
                return rt_call(l, "tandem_ptr_to_word", IR_T_I64, pt, a, 3);
            }
            if (want && want->k == TY_WORD && (!have || have->k != TY_WORD)) {
                IrVal a[3] = {as_type(l, inner, ast_type(src), IR_T_I64),
                              i32_const(l, n->line), i32_const(l, n->col)};
                IrType pt[3] = {IR_T_I64, IR_T_I32, IR_T_I32};
                return rt_call(l, "tandem_word_from_number", IR_T_I64, pt, a, 3);
            }
            if (have && have->k == TY_WORD && want && want->k == TY_NUMBER) {
                IrVal a[5] = {as_type(l, inner, IR_T_I64, IR_T_I64),
                              i32_const(l, want->bits),
                              i32_const(l, want->signedInt ? 1 : 0),
                              i32_const(l, n->line), i32_const(l, n->col)};
                IrType pt[5] = {IR_T_I64, IR_T_I32, IR_T_I32, IR_T_I32, IR_T_I32};
                if (l->std_tier)
                    return rt_call(l, "tandem_word_to_value", IR_T_I64, pt, a, 5);
                return rt_call(l, "tandem_word_to_number", IR_T_F64, pt, a, 5);
            }
            return inner;
        }
        case N_CHECK: {
            Node *inner = n->as.check.expr;
            IrVal v = as_type(l, emit_expr(l, inner), ast_type(inner), IR_T_I64);
            return emit_type_check(l, n, v);
        }
        default:
            compile_error(n->line, n->col, "this expression is not lowered by the own backend yet");
            return IR_NOVAL;
    }
}

// ---- statements -----------------------------------------------------------

static void emit_decl(L *l, Node *n) {
    Sym *s = n->as.decl.sym;
    if (!s) return;
    Var *v = var_find(l, s->id);
    if (v && s->captured && !v->is_cell && !v->is_global) v->is_cell = true;
    if (!v) {
        // Module-level symbol: global storage was created in the prepass.
        char gname[64];
        snprintf(gname, sizeof gname, ".Lg%d", s->id);
        IrVal addr = emit_inst(l, ir_global_addr(&l->b, ir_strdup(l->mod, gname)));
        var_add(l, s->id, addr, IR_T_I64, true, ir_strdup(l->mod, gname));
        v = var_find(l, s->id);
    }
    if (v->is_cell && !n->as.decl.init) {
        IrVal undef = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
        IrVal cell = x64_closure_cell_new(&l->b, undef);
        ir_store(&l->b, v->ptr, cell, 8);
        return;
    }
    if (n->as.decl.init) {
        IrVal init = emit_expr(l, n->as.decl.init);
        IrVal conv = as_type(l, init, ast_type(n->as.decl.init), v->ty);
        if (v->is_cell) {
            IrVal cell = x64_closure_cell_new(&l->b, conv);
            ir_store(&l->b, v->ptr, cell, 8);
        } else {
            ir_store(&l->b, v->ptr, conv, 8);
        }
    }
}


// ---- exception lowering host ---------------------------------------------
//
// x64_eh.c owns throw, try, finally and defer, and the pending-exception
// check after a call; these callbacks let it drive this lowerer's builder,
// blocks and variables.

static IrVal eh_host_expr(void *ud, Node *e) {
    L *l = ud;
    if (!e) return emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
    IrVal v = emit_expr(l, e);
    return as_type(l, v, ast_type(e), IR_T_I64);
}

static void eh_host_stmt(void *ud, Node *st) { emit_stmt((L *)ud, st); }

static bool eh_host_terminated(void *ud) { return ((L *)ud)->terminated; }

static void eh_host_set_terminated(void *ud, bool v) { ((L *)ud)->terminated = v; }

static IrBlock *eh_host_block_new(void *ud, const char *hint) {
    (void)hint;
    return ir_block_new(((L *)ud)->f, NULL);
}

static void eh_host_use_block(void *ud, IrBlock *blk) {
    L *l = ud;
    ir_builder_at(&l->b, blk);
    l->terminated = false;
}

static void eh_host_bind_catch(void *ud, Sym *sym, IrVal value) {
    L *l = ud;
    Var *v = sym ? var_find(l, sym->id) : NULL;
    if (v) var_write(l, v, value);
}

static int eh_host_loop_depth(void *ud, bool is_continue) {
    (void)is_continue;
    return ((L *)ud)->nloops;
}

static IrBlock *eh_host_loop_target(void *ud, bool is_continue) {
    L *l = ud;
    if (l->nloops <= 0) return NULL;
    return is_continue ? l->cont[l->nloops - 1] : l->brk[l->nloops - 1];
}

// Every named function keeps a Frame (runtime/core.c) in its own stack slot,
// linked into tandem_frame_top: the entry records the call site the caller
// stored, so Error.stack and an assertion trace name the path that reached it.
// The runtime swaps tandem_frame_top beside the stack switch, so a suspended
// coroutine keeps its own chain.
static void emit_frame_push(L *l, FnNode *fn) {
    if (!l->std_tier || !fn || !fn->name) return;
    IrVal frame = entry_alloca(l, 40, 8);
    IrVal name = emit_inst(l, ir_global_addr(&l->b, intern_cstring(l, fn->name)));
    IrType pt[2] = {IR_T_PTR, IR_T_PTR};
    IrSig *sig = ir_sig(l->mod, IR_T_VOID, 2, pt, false);
    rt_declare(l, "tandem_frame_push", sig);
    IrVal args[2] = {frame, name};
    emit_inst(l, ir_call(&l->b, "tandem_frame_push", sig, args, 2, 0));
    l->frame_slot = frame;
    l->frame_pushed = true;
}

static void emit_frame_pop(L *l) {
    if (!l->frame_pushed) return;
    IrType pt[1] = {IR_T_PTR};
    IrSig *sig = ir_sig(l->mod, IR_T_VOID, 1, pt, false);
    rt_declare(l, "tandem_frame_pop", sig);
    IrVal args[1] = {l->frame_slot};
    emit_inst(l, ir_call(&l->b, "tandem_frame_pop", sig, args, 1, 0));
}

static void eh_host_frame_pop(void *ud) { emit_frame_pop((L *)ud); }

// The runtime defines these globals once per program; a compiled Tandem module
// (runtime/tdm/*.tdm) has no emit_runtime_globals of its own, so declare any
// it refers to as external instead of tripping the verifier.
static void eh_declare_globals(L *l) {
    static const struct { const char *name; uint32_t bytes, align; } gs[] = {
        {"tandem_exception_flag", 4, 4},
        {"tandem_exception_value", 8, 8},
        {"tandem_here_line", 4, 4},
        {"tandem_here_col", 4, 4},
        {"tandem_here_file", 8, 8},
        {"tandem_frame_top", 8, 8},
        {"tandem_exc_line", 4, 4},
        {"tandem_exc_col", 4, 4},
        {"tandem_exc_file", 8, 8},
    };
    for (size_t k = 0; k < sizeof gs / sizeof gs[0]; k++)
        if (!ir_module_find_global(l->mod, gs[k].name))
            ir_module_global(l->mod, ir_strdup(l->mod, gs[k].name), gs[k].bytes,
                             gs[k].align, false, true, NULL, 0);
}

// Starts exception lowering for the function now open in l->f. The source path
// becomes an interned string global: throws and panics name that file, and the
// function stores it into tandem_here_file before its body runs.
static void eh_begin_path(L *l, const char *path) {
    l->eh = NULL;
    if (!l->std_tier) return;
    eh_declare_globals(l);
    const char *file_sym = NULL;
    if (path) file_sym = intern_cstring(l, path);
    memset(&l->ehhost, 0, sizeof l->ehhost);
    l->ehhost.ud = l;
    l->ehhost.mod = l->mod;
    l->ehhost.b = &l->b;
    l->ehhost.fn = l->f;
    l->ehhost.file_sym = file_sym;
    l->ehhost.expr = eh_host_expr;
    l->ehhost.stmt = eh_host_stmt;
    l->ehhost.terminated = eh_host_terminated;
    l->ehhost.set_terminated = eh_host_set_terminated;
    l->ehhost.block_new = eh_host_block_new;
    l->ehhost.use_block = eh_host_use_block;
    l->ehhost.bind_catch = eh_host_bind_catch;
    l->ehhost.loop_depth = eh_host_loop_depth;
    l->ehhost.loop_target = eh_host_loop_target;
    l->ehhost.frame_pop = eh_host_frame_pop;
    l->eh = eh_state_new(&l->ehhost);
    if (file_sym) {
        IrVal dst = emit_inst(l, ir_global_addr(&l->b, "tandem_here_file"));
        IrVal src = emit_inst(l, ir_global_addr(&l->b, file_sym));
        ir_store(&l->b, dst, src, 8);
    }
}

static void eh_begin(L *l, FnNode *fn) {
    eh_begin_path(l, fn && fn->mod ? fn->mod->path : NULL);
}

static void eh_end(L *l) {
    if (l->eh) eh_state_free(l->eh);
    l->eh = NULL;
}

// The span of the statement about to run: a panic with no span of its own
// reads tandem_here_line/col, and a frame trace records them at a call.
static void emit_here(L *l, Node *n) {
    if (l->eh && n->line > 0) {
        extern_global_store32(l, "tandem_here_line", i32_const(l, n->line));
        extern_global_store32(l, "tandem_here_col", i32_const(l, n->col));
    }
}

static void emit_stmt(L *l, Node *n) {
    if (!n || l->terminated) return;
    emit_here(l, n);
    if (l->eh && (n->kind == N_THROW || n->kind == N_TRY || n->kind == N_DEFER)) {
        if (eh_stmt(l->eh, n)) return;
    }
    switch (n->kind) {
        case N_EMPTY:
        case N_FN_DECL:
        case N_IFACE_DECL:
        case N_TYPE_ALIAS:
            return;
        case N_CLASS_DECL:
            emit_class_decl(l, n->as.classDecl.cls);
            return;
        case N_BLOCK: {
            NodeVec *items = &n->as.block.items;
            for (int i = 0; i < items->len; i++) {
                if (cur_block_terminated(l)) break;
                if (l->eh && items->data[i]->kind == N_DEFER) {
                    eh_defer(l->eh, items, i);
                    return;
                }
                emit_stmt(l, items->data[i]);
            }
            return;
        }
        case N_DESTRUCTURE: {
            for (int i = 0; i < n->as.destructure.items.len; i++)
                emit_stmt(l, n->as.destructure.items.data[i]);
            return;
        }
        case N_EXPR_STMT:
            emit_expr(l, n->as.exprStmt.expr);
            return;
        case N_ASSIGN:
            emit_expr(l, n);
            return;
        case N_DECL:
            emit_decl(l, n);
            return;
        case N_RETURN: {
            IrVal v = IR_NOVAL;
            if (l->ret != IR_T_VOID) {
                if (n->as.ret.arg) {
                    v = as_type(l, emit_expr(l, n->as.ret.arg),
                                ast_type(n->as.ret.arg), l->ret);
                } else if (l->std_tier) {
                    v = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
                } else {
                    v = emit_inst(l, ir_const_int(&l->b, l->ret, 0));
                }
            }
            if (l->eh && eh_exit_pending(l->eh)) {
                eh_exit(l->eh, EH_REASON_RETURN, v);
                l->terminated = true;
                return;
            }
            emit_frame_pop(l);
            if (l->ret == IR_T_VOID) ir_ret_void(&l->b);
            else ir_ret(&l->b, v);
            l->terminated = true;
            return;
        }
        case N_IF: {
            IrVal c = as_type(l, emit_expr(l, n->as.ifs.cond),
                              ast_type(n->as.ifs.cond), IR_T_I1);
            IrBlock *bt = ir_block_new(l->f, NULL);
            IrBlock *be = n->as.ifs.els ? ir_block_new(l->f, NULL) : NULL;
            IrBlock *bend = ir_block_new(l->f, NULL);
            ir_condbr(&l->b, c, bt, be ? be : bend);
            l->terminated = true;
            ir_builder_at(&l->b, bt);
            l->terminated = false;
            emit_stmt(l, n->as.ifs.then);
            bool tterm = l->terminated;
            if (!tterm) ir_br(&l->b, bend);
            l->terminated = true;
            bool eterm = false;
            if (be) {
                ir_builder_at(&l->b, be);
                l->terminated = false;
                emit_stmt(l, n->as.ifs.els);
                eterm = l->terminated;
                if (!eterm) ir_br(&l->b, bend);
                l->terminated = true;
            }
            if (tterm && eterm && be) {
                // Both arms returned their own terminator; the join block is
                // still emitted for the other arms' edges and marked dead.
                ir_builder_at(&l->b, bend);
                ir_unreachable(&l->b);
                l->terminated = true;
                return;
            }
            ir_builder_at(&l->b, bend);
            l->terminated = false;
            return;
        }
        case N_WHILE: {
            const char *lbl = l->pending_label; l->pending_label = NULL;
            IrBlock *lcond = ir_block_new(l->f, NULL);
            IrBlock *lbody = ir_block_new(l->f, NULL);
            IrBlock *lend = ir_block_new(l->f, NULL);
            ir_br(&l->b, lcond);
            l->terminated = true;
            ir_builder_at(&l->b, lcond);
            l->terminated = false;
            IrVal c = as_type(l, emit_expr(l, n->as.whileLoop.cond),
                              ast_type(n->as.whileLoop.cond), IR_T_I1);
            ir_condbr(&l->b, c, lbody, lend);
            l->terminated = true;
            ir_builder_at(&l->b, lbody);
            l->terminated = false;
            l->brk[l->nloops] = lend;
            l->cont[l->nloops] = lcond;
            l->brk_name[l->nloops] = lbl;
            l->cont_name[l->nloops] = lbl;
            l->nloops++;
            emit_stmt(l, n->as.whileLoop.body);
            l->nloops--;
            if (!l->terminated) ir_br(&l->b, lcond);
            ir_builder_at(&l->b, lend);
            l->terminated = false;
            return;
        }
        case N_DO_WHILE: {
            const char *lbl = l->pending_label; l->pending_label = NULL;
            IrBlock *lbody = ir_block_new(l->f, NULL);
            IrBlock *lcond = ir_block_new(l->f, NULL);
            IrBlock *lend = ir_block_new(l->f, NULL);
            ir_br(&l->b, lbody);
            l->terminated = true;
            ir_builder_at(&l->b, lbody);
            l->terminated = false;
            l->brk[l->nloops] = lend;
            l->cont[l->nloops] = lcond;
            l->brk_name[l->nloops] = lbl;
            l->cont_name[l->nloops] = lbl;
            l->nloops++;
            emit_stmt(l, n->as.doWhile.body);
            l->nloops--;
            if (!l->terminated) ir_br(&l->b, lcond);
            ir_builder_at(&l->b, lcond);
            l->terminated = false;
            IrVal c = as_type(l, emit_expr(l, n->as.doWhile.cond),
                              ast_type(n->as.doWhile.cond), IR_T_I1);
            ir_condbr(&l->b, c, lbody, lend);
            l->terminated = true;
            ir_builder_at(&l->b, lend);
            l->terminated = false;
            return;
        }
        case N_FOR: {
            const char *lbl = l->pending_label; l->pending_label = NULL;
            IrBlock *linit = ir_block_new(l->f, NULL);
            IrBlock *lcond = ir_block_new(l->f, NULL);
            IrBlock *lbody = ir_block_new(l->f, NULL);
            IrBlock *lupd = ir_block_new(l->f, NULL);
            IrBlock *lend = ir_block_new(l->f, NULL);
            ir_br(&l->b, linit);
            l->terminated = true;
            ir_builder_at(&l->b, linit);
            l->terminated = false;
            if (n->as.forLoop.init) emit_stmt(l, n->as.forLoop.init);
            if (!l->terminated) ir_br(&l->b, lcond);
            l->terminated = true;
            ir_builder_at(&l->b, lcond);
            l->terminated = false;
            if (n->as.forLoop.cond) {
                IrVal c = as_type(l, emit_expr(l, n->as.forLoop.cond),
                                  ast_type(n->as.forLoop.cond), IR_T_I1);
                ir_condbr(&l->b, c, lbody, lend);
            } else {
                ir_br(&l->b, lbody);
            }
            l->terminated = true;
            ir_builder_at(&l->b, lbody);
            l->terminated = false;
            l->brk[l->nloops] = lend;
            l->cont[l->nloops] = lupd;
            l->brk_name[l->nloops] = lbl;
            l->cont_name[l->nloops] = lbl;
            l->nloops++;
            emit_stmt(l, n->as.forLoop.body);
            l->nloops--;
            if (!l->terminated) ir_br(&l->b, lupd);
            l->terminated = true;
            ir_builder_at(&l->b, lupd);
            l->terminated = false;
            if (n->as.forLoop.init && n->as.forLoop.init->kind == N_DECL) {
                Sym *ls = n->as.forLoop.init->as.decl.sym;
                Var *lv = ls ? var_find(l, ls->id) : NULL;
                if (lv && lv->is_cell) {
                    IrVal oldcell = emit_inst(l, ir_load(&l->b, lv->ptr, IR_T_I64, 8));
                    IrVal lval = x64_closure_cell_get(&l->b, oldcell);
                    IrVal ncell = x64_closure_cell_new(&l->b, lval);
                    ir_store(&l->b, lv->ptr, ncell, 8);
                }
            }
            if (n->as.forLoop.update) emit_expr(l, n->as.forLoop.update);
            ir_br(&l->b, lcond);
            l->terminated = true;
            ir_builder_at(&l->b, lend);
            l->terminated = false;
            return;
        }
        case N_FOR_OF: {
            const char *lbl = l->pending_label; l->pending_label = NULL;
            if (!l->std_tier) {
                compile_error(n->line, n->col, "this statement is not lowered by the own backend yet");
                return;
            }
            Node *iterNode = n->as.forOf.iter;
            IrVal itv = as_type(l, emit_expr(l, iterNode), ast_type(iterNode), IR_T_I64);
            IrVal a3[3] = {itv, i32_const(l, n->line), i32_const(l, n->col)};
            IrType p3[3] = {IR_T_I64, IR_T_I32, IR_T_I32};
            IrBlock *lcond = ir_block_new(l->f, NULL);
            IrBlock *lbody = ir_block_new(l->f, NULL);
            IrBlock *lend = ir_block_new(l->f, NULL);
            IrVal state = rt_call(l, n->as.forOf.isAwait ? "tandem_async_iter_begin" : "tandem_iter_begin",
                                  IR_T_I64, p3, a3, 3);
            ir_br(&l->b, lcond);
            l->terminated = true;
            ir_builder_at(&l->b, lcond);
            l->terminated = false;
            IrType p1[1] = {IR_T_I64};
            IrVal item;
            if (n->as.forOf.isAwait) {
                IrVal promise = rt_call(l, "tandem_async_iter_next", IR_T_I64, p1, &state, 1);
                IrVal aw[3] = {promise, i32_const(l, n->line), i32_const(l, n->col)};
                IrType apt[3] = {IR_T_I64, IR_T_I32, IR_T_I32};
                IrVal res = rt_call(l, "tandem_await", IR_T_I64, apt, aw, 3);
                IrVal ptr = x64_closure_env(&l->b, res);
                IrVal doneSlot = emit_inst(l, ir_gep_const(&l->b, ptr, OFF_RESULT_DONE));
                IrVal done = emit_inst(l, ir_load(&l->b, doneSlot, IR_T_I32, 4));
                IrVal zero = i32_const(l, 0);
                IrVal isDone = emit_inst(l, ir_icmp(&l->b, IR_ICMP_NE, done, zero));
                ir_condbr(&l->b, isDone, lend, lbody);
                l->terminated = true;
                ir_builder_at(&l->b, lbody);
                l->terminated = false;
                IrVal valSlot = emit_inst(l, ir_gep_const(&l->b, ptr, OFF_RESULT_VALUE));
                item = emit_inst(l, ir_load(&l->b, valSlot, IR_T_I64, 8));
            } else {
                item = rt_call(l, "tandem_iter_step", IR_T_I64, p1, &state, 1);
                IrVal done = rt_call(l, "tandem_iter_done", IR_T_I1, p1, &state, 1);
                ir_condbr(&l->b, done, lend, lbody);
                l->terminated = true;
                ir_builder_at(&l->b, lbody);
                l->terminated = false;
            }
            if (n->as.forOf.ann) {
                Node chk;
                memset(&chk, 0, sizeof chk);
                chk.kind = N_CHECK;
                chk.line = n->line;
                chk.col = n->col;
                chk.as.check.ann = n->as.forOf.ann;
                chk.as.check.what = str_fmt("'%s'", n->as.forOf.name ? n->as.forOf.name : "");
                item = emit_type_check(l, &chk, item);
            }
            Sym *sym = n->as.forOf.sym;
            Var *v = sym ? var_find(l, sym->id) : NULL;
            if (v && v->is_cell) {
                IrVal cell = x64_closure_cell_new(&l->b, item);
                ir_store(&l->b, v->ptr, cell, 8);
            } else if (v) {
                ir_store(&l->b, v->ptr, item, 8);
            }
            l->brk[l->nloops] = lend;
            l->cont[l->nloops] = lcond;
            l->brk_name[l->nloops] = lbl;
            l->cont_name[l->nloops] = lbl;
            l->nloops++;
            emit_stmt(l, n->as.forOf.body);
            l->nloops--;
            if (!cur_block_terminated(l)) ir_br(&l->b, lcond);
            l->terminated = true;
            ir_builder_at(&l->b, lend);
            l->terminated = false;
            return;
        }
        case N_SWITCH: {
            if (!l->std_tier) {
                compile_error(n->line, n->col, "this statement is not lowered by the own backend yet");
                return;
            }
            Node *discNode = n->as.switchStmt.disc;
            IrVal dv = as_type(l, emit_expr(l, discNode), ast_type(discNode), IR_T_I64);
            IrVal slot = entry_alloca(l, 8, 8);
            ir_store(&l->b, slot, dv, 8);
            int nc = n->as.switchStmt.cases.len;
            IrBlock *lend = ir_block_new(l->f, NULL);
            IrBlock **cb = (IrBlock **)calloc((size_t)(nc ? nc : 1), sizeof(IrBlock *));
            int defidx = -1;
            for (int i = 0; i < nc; i++) {
                Node *cl = n->as.switchStmt.cases.data[i];
                cb[i] = ir_block_new(l->f, NULL);
                if (!cl->as.caseClause.test) defidx = i;
            }
            // Dispatch: strict equality against each test in source order.
            for (int i = 0; i < nc; i++) {
                Node *cl = n->as.switchStmt.cases.data[i];
                if (!cl->as.caseClause.test) continue;
                IrVal cur = emit_inst(l, ir_load(&l->b, slot, IR_T_I64, 8));
                Node *tn = cl->as.caseClause.test;
                IrVal tv = as_type(l, emit_expr(l, tn), ast_type(tn), IR_T_I64);
                IrVal eq = rt_call(l, "tandem_strict_eq", IR_T_I1,
                                   (IrType[2]){IR_T_I64, IR_T_I64},
                                   (IrVal[2]){cur, tv}, 2);
                IrBlock *nt = ir_block_new(l->f, NULL);
                ir_condbr(&l->b, eq, cb[i], nt);
                l->terminated = true;
                ir_builder_at(&l->b, nt);
                l->terminated = false;
            }
            if (defidx >= 0) {
                ir_br(&l->b, cb[defidx]);
            } else {
                ir_br(&l->b, lend);
            }
            l->terminated = true;
            l->brk[l->nloops] = lend;
            l->cont[l->nloops] = l->nloops > 0 ? l->cont[l->nloops - 1] : lend;
            l->nloops++;
            for (int i = 0; i < nc; i++) {
                ir_builder_at(&l->b, cb[i]);
                l->terminated = false;
                Node *cl = n->as.switchStmt.cases.data[i];
                for (int k = 0; k < cl->as.caseClause.body.len; k++) {
                    if (cur_block_terminated(l)) break;
                    emit_stmt(l, cl->as.caseClause.body.data[k]);
                }
                if (!cur_block_terminated(l)) {
                    if (i + 1 < nc) ir_br(&l->b, cb[i + 1]);
                    else ir_br(&l->b, lend);
                }
            }
            l->nloops--;
            free(cb);
            ir_builder_at(&l->b, lend);
            l->terminated = false;
            return;
        }
        case N_TRY: {
            if (!l->std_tier || l->ncatch >= 64) {
                compile_error(n->line, n->col, "this statement is not lowered by the own backend yet");
                return;
            }
            Node *handler = n->as.tryStmt.handler;
            Node *fin = n->as.tryStmt.finalizer;
            IrBlock *catchb = handler ? ir_block_new(l->f, NULL) : NULL;
            IrBlock *finb = fin ? ir_block_new(l->f, NULL) : NULL;
            IrBlock *endb = ir_block_new(l->f, NULL);
            IrBlock *bodyb = ir_block_new(l->f, NULL);
            IrBlock *after = finb ? finb : endb;
            if (finb) {
                IrVal zero = emit_inst(l, ir_const_bool(&l->b, false));
                ir_condbr(&l->b, zero, finb, bodyb);
                l->terminated = true;
            } else {
                ir_br(&l->b, bodyb);
                l->terminated = true;
            }
            ir_builder_at(&l->b, bodyb);
            l->terminated = false;
            if (catchb) l->catch_blocks[l->ncatch++] = catchb;
            if (catchb) exc_check(l);
            emit_stmt(l, n->as.tryStmt.body);
            if (catchb) l->ncatch--;
            if (!cur_block_terminated(l)) ir_br(&l->b, after);
            l->terminated = true;
            if (catchb) {
                ir_builder_at(&l->b, catchb);
                l->terminated = false;
                IrVal ev = extern_global_load(l, "tandem_exception_value");
                extern_global_store32(l, "tandem_exception_flag", i32_const(l, 0));
                IrVal undefv = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
                extern_global_store64(l, "tandem_exception_value", undefv);
                Sym *cs = n->as.tryStmt.sym;
                Var *cv = cs ? var_find(l, cs->id) : NULL;
                if (cv) var_write(l, cv, ev);
                emit_stmt(l, handler);
                if (!cur_block_terminated(l)) ir_br(&l->b, after);
                l->terminated = true;
            }
            if (finb) {
                ir_builder_at(&l->b, finb);
                l->terminated = false;
                emit_stmt(l, fin);
                if (!cur_block_terminated(l)) ir_br(&l->b, endb);
                l->terminated = true;
            }
            ir_builder_at(&l->b, endb);
            l->terminated = false;
            return;
        }
        case N_THROW: {
            if (!l->std_tier) {
                compile_error(n->line, n->col, "this statement is not lowered by the own backend yet");
                return;
            }
            IrVal v = IR_NOVAL;
            if (n->as.throwStmt.arg)
                v = as_type(l, emit_expr(l, n->as.throwStmt.arg),
                            ast_type(n->as.throwStmt.arg), IR_T_I64);
            else
                v = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
            extern_global_store64(l, "tandem_exception_value", v);
            extern_global_store32(l, "tandem_exc_line", i32_const(l, n->line));
            extern_global_store32(l, "tandem_exception_flag", i32_const(l, 1));
            if (l->ncatch > 0) {
                ir_br(&l->b, l->catch_blocks[l->ncatch - 1]);
                l->terminated = true;
                return;
            }
            if (l->is_entry) {
                IrType pt0[1] = {IR_T_I64};
                IrSig *sig = ir_sig(l->mod, IR_T_VOID, 0, pt0, false);
                rt_declare(l, "tandem_uncaught", sig);
                ir_call(&l->b, "tandem_uncaught", sig, NULL, 0, 0);
                ir_unreachable(&l->b);
            } else if (l->ret == IR_T_VOID) {
                emit_frame_pop(l);
                ir_ret_void(&l->b);
            } else {
                emit_frame_pop(l);
                ir_ret(&l->b, emit_inst(l, ir_const_int(&l->b, IR_T_I64, 0)));
            }
            l->terminated = true;
            return;
        }
        case N_BREAK:
        case N_CONTINUE: {
            if (l->nloops == 0) {
                compile_error(n->line, n->col, "'break'/'continue' outside a loop");
                return;
            }
            int idx = l->nloops - 1;
            if (n->as.jump.label) {
                idx = -1;
                for (int k = l->nloops - 1; k >= 0; k--) {
                    const char *nm = n->kind == N_BREAK ? l->brk_name[k] : l->cont_name[k];
                    if (nm && strcmp(nm, n->as.jump.label) == 0) { idx = k; break; }
                }
                if (idx < 0) {
                    compile_error(n->line, n->col, "Unknown label '%s' for '%s'",
                                  n->as.jump.label,
                                  n->kind == N_BREAK ? "break" : "continue");
                    return;
                }
            }
            if (l->eh && eh_exit_pending(l->eh)) {
                eh_exit(l->eh, n->kind == N_BREAK ? EH_REASON_BREAK : EH_REASON_CONTINUE,
                        IR_NOVAL);
                l->terminated = true;
                return;
            }
            IrBlock *dest = n->kind == N_BREAK ? l->brk[idx] : l->cont[idx];
            ir_br(&l->b, dest);
            l->terminated = true;
            return;
        }
        case N_LABEL: {
            l->pending_label = n->as.label.name;
            emit_stmt(l, n->as.label.stmt);
            l->pending_label = NULL;
            return;
        }
        default:
            compile_error(n->line, n->col, "this statement is not lowered by the own backend yet");
            return;
    }
}

// ---- functions and module -------------------------------------------------

typedef struct {
    FnNode *fn;
    char *name;
} FnDeclEntry;

static const char *fn_ir_name(L *l, FnNode *fn) {
    char buf[64];
    snprintf(buf, sizeof buf, "t_fn_%d", fn->info ? fn->info->id : fn->line);
    return ir_strdup(l->mod, buf);
}

static IrFunc *declare_fn(L *l, FnNode *fn) {
    IrType pt[32];
    uint32_t np = (uint32_t)fn->params.len;
    for (uint32_t i = 0; i < np && i < 32; i++) {
        Param *p = fn->params.data[i];
        Ty *t = p->ann ? ann_to_ty(p->ann) : (p->sym ? p->sym->ty : NULL);
        if (!t) t = p->sym ? p->sym->ty : NULL;
        IrType it = IR_T_I64;
        if (t) {
            if (t->k == TY_BOOLEAN) it = IR_T_I1;
            else if (t->k == TY_NUMBER && t->bits == 0) it = IR_T_F64;
            else if (t->k == TY_NUMBER) it = IR_T_I64;
        }
        if (l->std_tier) it = IR_T_I64;
        pt[i] = it;
    }
    Ty *rt = fn->ret ? ann_to_ty(fn->ret) : NULL;
    if (!rt && fn->info) rt = fn->info->retTy;
    IrType ret = IR_T_I64;
    if (rt) {
        if (rt->k == TY_BOOLEAN) ret = IR_T_I1;
        else if (rt->k == TY_NUMBER && rt->bits == 0) ret = IR_T_F64;
        else if (rt->k == TY_NEVER) ret = IR_T_I64;
    }
    if (l->std_tier) ret = IR_T_I64;
    const char *name = fn_ir_name(l, fn);
    IrSig *sig = ir_sig(l->mod, ret, np, pt, false);
    IrFunc *irf = ir_module_func(l->mod, name, sig, false);
    fn_add(l, fn, irf, name);
    return irf;
}

static void install_globals(L *l) {
    for (int i = 0; i < l->ngsyms; i++) {
        char gname[64];
        snprintf(gname, sizeof gname, ".Lg%d", l->gsyms[i]);
        IrVal addr = emit_inst(l, ir_global_addr(&l->b, ir_strdup(l->mod, gname)));
        var_add(l, l->gsyms[i], addr, IR_T_I64, true, ir_strdup(l->mod, gname));
    }
}

static bool cur_block_terminated(L *l) {
    IrBlock *b = l->b.block;
    return b && b->last && ir_op_is_terminator(b->last->op);
}

static IrVal resolve_param_default(L *l, Param *p, IrVal arg) {
    if (!p->def || !l->std_tier) return arg;
    IrVal slot = entry_alloca(l, 8, 8);
    ir_store(&l->b, slot, arg, 8);
    IrVal undef = emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
    IrVal isnull = emit_inst(l, ir_icmp(&l->b, IR_ICMP_EQ, arg, undef));
    IrBlock *defb = ir_block_new(l->f, NULL);
    IrBlock *join = ir_block_new(l->f, NULL);
    ir_condbr(&l->b, isnull, defb, join);
    l->terminated = true;
    ir_builder_at(&l->b, defb);
    l->terminated = false;
    IrVal dv = as_type(l, emit_expr(l, p->def), ast_type(p->def), IR_T_I64);
    ir_store(&l->b, slot, dv, 8);
    if (!cur_block_terminated(l)) ir_br(&l->b, join);
    l->terminated = true;
    ir_builder_at(&l->b, join);
    l->terminated = false;
    return emit_inst(l, ir_load(&l->b, slot, IR_T_I64, 8));
}

static IrFunc *ensure_closure_fn(L *l, FnNode *fn) {
    FnMap *fm = fn_find(l, fn);
    if (fm) return fm->irf;
    const char *name = fn_ir_name(l, fn);
    IrSig *sig = x64_closure_code_sig(l->mod);
    IrFunc *irf = ir_module_func(l->mod, name, sig, false);
    fn_add(l, fn, irf, name);

    IrFunc *sav_f = l->f;
    IrBuilder sav_b = l->b;
    bool sav_has_this = l->has_this;
    IrVal sav_this_val = l->this_val;
    Var *sav_vars = l->vars;
    int sav_nvars = l->nvars, sav_capvars = l->capvars;
    int sav_nloops = l->nloops;
    IrType sav_ret = l->ret;
    bool sav_term = l->terminated;
    int sav_ncatch = l->ncatch;
    bool sav_is_entry = l->is_entry;
    EhState *sav_eh = l->eh;
    EhHost sav_ehhost = l->ehhost;
    IrVal sav_frame = l->frame_slot;
    bool sav_frame_pushed = l->frame_pushed;

    l->f = irf;
    l->vars = NULL;
    l->nvars = l->capvars = 0;
    l->nloops = 0;
    l->ret = IR_T_I64;
    l->terminated = false;
    l->has_this = fn->owner != NULL;
    l->this_val = 0;
    l->ncatch = 0;
    l->is_entry = false;
    l->frame_pushed = false;
    l->eh = NULL;
    ir_builder_init(&l->b, l->mod, irf);
    IrBlock *entry = ir_func_entry(irf);
    ir_builder_at(&l->b, entry);
    install_globals(l);

    IrVal methodClosure = IR_NOVAL;
    if (fn->owner && fn->captures.len > 0) {
        const char *mname = fn->name ? fn->name : "constructor";
        IrVal ma[2] = {(IrVal)0, cstring_ptr(l, mname)};
        IrType mp[2] = {IR_T_I64, IR_T_PTR};
        methodClosure = rt_call(l, "tandem_method_closure", IR_T_I64, mp, ma, 2);
    }
    for (int i = 0; i < fn->captures.len; i++) {
        Sym *cs = fn->captures.data[i];
        Var *gv = cs ? var_find(l, cs->id) : NULL;
        if (gv && gv->is_global) continue;
        if (cs && (cs->kind == SYM_FN || cs->constFn))
            continue;
        IrVal slot = entry_alloca(l, 8, 8);
        IrVal cell = x64_closure_get_cell(&l->b,
                                          fn->owner ? methodClosure : (IrVal)0,
                                          (uint32_t)i);
        ir_store(&l->b, slot, cell, 8);
        var_add_cell(l, cs ? cs->id : -1, slot);
    }
    if (fn->recvParam && fn->recvParam->sym && !var_find(l, fn->recvParam->sym->id)) {
        IrVal slot = entry_alloca(l, 8, 8);
        int sid = fn->recvParam->sym->id;
        if (fn->recvParam->sym->captured) {
            IrVal cell = x64_closure_cell_new(&l->b, 0);
            ir_store(&l->b, slot, cell, 8);
            var_add_cell(l, sid, slot);
        } else {
            var_add(l, sid, slot, IR_T_I64, false, NULL);
            ir_store(&l->b, slot, 0, 8);
        }
    }
    bool memcall = fn->info && fn->info->isMem;
    bool has_rest = false;
    for (int i = 0; i < (int)fn->params.len; i++)
        if (fn->params.data[i]->rest) has_rest = true;
    IrVal restbuf = IR_NOVAL;
    if (has_rest && !memcall) {
        restbuf = entry_alloca(l, 48, 8);
        for (int k = 0; k < 6; k++) {
            IrVal slot = emit_inst(l, ir_gep_const(&l->b, restbuf, (int64_t)(k * 8)));
            ir_store(&l->b, slot, (IrVal)(2 + k), 8);
        }
    }
    int argi = 0;
    for (int i = 0; i < (int)fn->params.len; i++) {
        Param *p = fn->params.data[i];
        IrVal arg;
        if (p->isReceiver) {
            arg = 0;
        } else if (memcall) {
            IrVal argvp = emit_inst(l, ir_inttoptr(&l->b, (IrVal)2));
            if (p->rest) {
                IrVal rargs[3] = {argvp, i32_const(l, argi), (IrVal)1};
                IrType rpt[3] = {IR_T_PTR, IR_T_I32, IR_T_I32};
                arg = rt_call(l, "tandem_array_from_range", IR_T_I64, rpt, rargs, 3);
            } else {
                IrVal slot = emit_inst(l, ir_gep_const(&l->b, argvp, (int64_t)(argi * 8)));
                arg = emit_inst(l, ir_load(&l->b, slot, IR_T_I64, 8));
            }
            argi++;
        } else if (p->rest && restbuf != IR_NOVAL) {
            IrVal rargs[3] = {restbuf, i32_const(l, argi), (IrVal)1};
            IrType rpt[3] = {IR_T_PTR, IR_T_I32, IR_T_I32};
            arg = rt_call(l, "tandem_array_from_range", IR_T_I64, rpt, rargs, 3);
            argi++;
        } else if (argi < 6) {
            arg = (IrVal)(2 + argi);
            argi++;
        } else {
            continue;
        }
        arg = resolve_param_default(l, p, arg);
        if (fn->info) {
            bool ctor_checked_at_sites = fn->isCtor && l->an && !l->an->hasDynamicNew;
            bool checked = false;
            for (int k = 0; k < fn->info->entryChecks.len && !ctor_checked_at_sites; k++)
                if (fn->info->entryChecks.data[k] == p) { checked = true; break; }
            if (checked) {
                Node chk;
                memset(&chk, 0, sizeof chk);
                chk.kind = N_CHECK;
                chk.line = p->line;
                chk.col = p->col;
                chk.as.check.ann = p->ann;
                chk.as.check.what = str_fmt(
                    "parameter '%s' of %s", param_label(p),
                    fn->name ? str_fmt("'%s'", fn->name) : "anonymous function");
                arg = emit_type_check(l, &chk, arg);
            }
        }
        IrVal slot = entry_alloca(l, 8, 8);
        int sid = p->sym ? p->sym->id : -1;
        if (p->sym && p->sym->captured) {
            IrVal cell = x64_closure_cell_new(&l->b, arg);
            ir_store(&l->b, slot, cell, 8);
            var_add_cell(l, sid, slot);
        } else {
            var_add(l, sid, slot, IR_T_I64, false, NULL);
            ir_store(&l->b, slot, arg, 8);
        }
    }
    if (fn->boundSym && !var_find(l, fn->boundSym->id)) {
        IrVal slot = entry_alloca(l, 8, 8);
        ir_store(&l->b, slot, 0, 8);
        var_add(l, fn->boundSym->id, slot, IR_T_I64, false, NULL);
    }
    if (fn->sym && !var_find(l, fn->sym->id)) {
        IrVal slot = entry_alloca(l, 8, 8);
        ir_store(&l->b, slot, 0, 8);
        var_add(l, fn->sym->id, slot, IR_T_I64, false, NULL);
    }
    declare_locals(l, fn->body);
    eh_begin(l, fn);
    emit_frame_push(l, fn);
    emit_stmt(l, fn->body);
    eh_end(l);
    if (!cur_block_terminated(l)) {
        emit_frame_pop(l);
        ir_ret(&l->b, emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V)));
    }

    free(l->vars);
    l->f = sav_f;
    l->b = sav_b;
    l->vars = sav_vars;
    l->nvars = sav_nvars;
    l->capvars = sav_capvars;
    l->nloops = sav_nloops;
    l->has_this = sav_has_this;
    l->this_val = sav_this_val;
    l->ncatch = sav_ncatch;
    l->is_entry = sav_is_entry;
    l->eh = sav_eh;
    l->ehhost = sav_ehhost;
    l->frame_slot = sav_frame;
    l->frame_pushed = sav_frame_pushed;
    l->ret = sav_ret;
    l->terminated = sav_term;
    return irf;
}

static void lower_fn(L *l, FnNode *fn) {
    FnMap *fm = fn_find(l, fn);
    if (!fm) return;
    IrFunc *irf = fm->irf;
    l->f = irf;
    l->nvars = 0;
    l->nloops = 0;
    l->ncatch = 0;
    ir_builder_init(&l->b, l->mod, irf);
    IrBlock *entry = ir_func_entry(irf);
    ir_builder_at(&l->b, entry);
    l->terminated = false;
    l->ret = irf->sig->ret;
    install_globals(l);

    // Parameters become frame slots, filled from the incoming argument values.
    for (int i = 0; i < (int)fn->params.len; i++) {
        Param *p = fn->params.data[i];
        IrType pt = (uint32_t)i < irf->sig->nparams ? irf->sig->params[i] : IR_T_I64;
        IrVal arg = resolve_param_default(l, p, (IrVal)i);
        if (fn->info) {
            bool ctor_checked_at_sites = fn->isCtor && l->an && !l->an->hasDynamicNew;
            bool checked = false;
            for (int k = 0; k < fn->info->entryChecks.len && !ctor_checked_at_sites; k++)
                if (fn->info->entryChecks.data[k] == p) { checked = true; break; }
            if (checked) {
                Node chk;
                memset(&chk, 0, sizeof chk);
                chk.kind = N_CHECK;
                chk.line = p->line;
                chk.col = p->col;
                chk.as.check.ann = p->ann;
                chk.as.check.what = str_fmt(
                    "parameter '%s' of %s", param_label(p),
                    fn->name ? str_fmt("'%s'", fn->name) : "anonymous function");
                arg = emit_type_check(l, &chk, arg);
            }
        }
        IrVal slot = entry_alloca(l, 8, 8);
        int sid = p->sym ? p->sym->id : -1;
        if (p->sym && p->sym->captured) {
            IrVal cell = x64_closure_cell_new(&l->b, arg);
            ir_store(&l->b, slot, cell, 8);
            var_add_cell(l, sid, slot);
        } else {
            var_add(l, sid, slot, pt, false, NULL);
            ir_store(&l->b, slot, arg, 8);
        }
    }
    declare_locals(l, fn->body);
    eh_begin(l, fn);
    l->frame_pushed = false;
    emit_frame_push(l, fn);
    emit_stmt(l, fn->body);
    eh_end(l);
    if (!cur_block_terminated(l)) {
        emit_frame_pop(l);
        if (l->ret == IR_T_VOID) ir_ret_void(&l->b);
        else if (l->std_tier)
            ir_ret(&l->b, emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V)));
        else if (l->ret == IR_T_F64)
            ir_ret(&l->b, emit_inst(l, ir_const_f64(&l->b, 0.0)));
        else ir_ret(&l->b, emit_inst(l, ir_const_int(&l->b, l->ret, 0)));
    }
}

// Globals the runtime and the full IR generator expect the program to define.
static bool value_global_name(const char *name) {
    if (!name) return false;
    if (strncmp(name, "ns_", 3) == 0) return true;
    if (strcmp(name, "tandem_exception_value") == 0) return true;
    if (strncmp(name, ".Lg", 3) == 0) return true;
    if (strncmp(name, "cls_", 4) == 0) return true;
    return false;
}

static void emit_gc_roots(L *l) {
    IrType pt[1] = {IR_T_PTR};
    for (IrGlobal *g = l->mod->globals; g; g = g->next) {
        if (g->size != 8 || g->is_const || g->is_extern) continue;
        if (!value_global_name(g->name)) continue;
        IrVal addr = emit_inst(l, ir_global_addr(&l->b, g->name));
        rt_call_void(l, "tandem_gc_add_root", pt, &addr, 1);
    }
}

static IfaceDecl **ifaces_by_id(Program *prog, int nifaces) {
    IfaceDecl **by = (IfaceDecl **)calloc((size_t)(nifaces > 0 ? nifaces : 1),
                                         sizeof *by);
    for (int i = 0; i < prog->modules.len; i++) {
        Module *m = prog->modules.data[i];
        for (int j = 0; j < m->body.len; j++) {
            Node *st = m->body.data[j];
            if (st->kind != N_IFACE_DECL || !st->as.ifaceDecl.iface) continue;
            IfaceDecl *iface = st->as.ifaceDecl.iface;
            if (iface->id >= 0 && iface->id < nifaces) by[iface->id] = iface;
        }
    }
    return by;
}

static void emit_check_tables(L *l) {
    Analyzed *a = l->an;
    Program *prog = a->prog;
    int nclasses = prog->nextClassId;
    if (nclasses > 0) {
        IrVal refs = emit_inst(l, ir_global_addr(&l->b, "tandem_classrefs"));
        for (int i = 0; i < nclasses; i++) {
            char nm[32];
            snprintf(nm, sizeof nm, "cls_%d", i);
            IrVal cls = emit_inst(l, ir_global_addr(&l->b, ir_strdup(l->mod, nm)));
            IrVal slot = emit_inst(l, ir_gep_const(&l->b, refs, (int64_t)i * 8));
            ir_store(&l->b, slot, cls, 8);
        }
    }
    int nmods = prog->modules.len;
    if (nmods > 0) {
        IrVal paths = emit_inst(l, ir_global_addr(&l->b, "tandem_modulepaths"));
        IrVal fns = emit_inst(l, ir_global_addr(&l->b, "tandem_nsfns"));
        for (int i = 0; i < nmods; i++) {
            Module *m = prog->modules.data[i];
            IrVal ps = emit_inst(l, ir_gep_const(&l->b, paths, (int64_t)i * 8));
            ir_store(&l->b, ps, cstring_ptr(l, m && m->path ? m->path : ""), 8);
            char nm[64];
            snprintf(nm, sizeof nm, "t_modns_%d", m ? m->id : i);
            IrVal fa = emit_inst(l, ir_global_addr(&l->b, ir_strdup(l->mod, nm)));
            IrVal fs = emit_inst(l, ir_gep_const(&l->b, fns, (int64_t)i * 8));
            ir_store(&l->b, fs, fa, 8);
        }
    }
    int nifaces = prog->nextIfaceId;
    if (nifaces <= 0) return;
    IfaceDecl **by = ifaces_by_id(prog, nifaces);
    IrVal names = emit_inst(l, ir_global_addr(&l->b, "tandem_ifacenames"));
    IrVal ranges = emit_inst(l, ir_global_addr(&l->b, "tandem_ifacerange"));
    IrVal mems = emit_inst(l, ir_global_addr(&l->b, "tandem_ifacemems"));
    int mstart = 0;
    for (int i = 0; i < nifaces; i++) {
        IfaceDecl *iface = by[i];
        IrVal nslot = emit_inst(l, ir_gep_const(&l->b, names, (int64_t)i * 8));
        ir_store(&l->b, nslot, cstring_ptr(l, iface && iface->name ? iface->name : "?"), 8);
        IrVal rslot = emit_inst(l, ir_gep_const(&l->b, ranges, (int64_t)i * 8));
        ir_store(&l->b, rslot, i32_const(l, mstart), 4);
        int count = iface ? iface->members.len : 0;
        IrVal cslot = emit_inst(l, ir_gep_const(&l->b, rslot, 4));
        ir_store(&l->b, cslot, i32_const(l, count), 4);
        for (int j = 0; iface && j < iface->members.len; j++) {
            IfaceMember *m = iface->members.data[j];
            int flags = (m->optional ? IFACE_MEM_OPTIONAL : 0) |
                        (m->isMethod ? IFACE_MEM_METHOD : 0);
            int ann = m->isMethod ? -1 : (m->ann ? ann_table_intern(&a->anns, m->ann) : -1);
            IrVal mslot = emit_inst(l, ir_gep_const(&l->b, mems, (int64_t)mstart * 16));
            ir_store(&l->b, mslot, cstring_ptr(l, m->name ? m->name : ""), 8);
            IrVal aslot = emit_inst(l, ir_gep_const(&l->b, mslot, 8));
            ir_store(&l->b, aslot, i32_const(l, ann), 4);
            IrVal fslot = emit_inst(l, ir_gep_const(&l->b, mslot, 12));
            ir_store(&l->b, fslot, i32_const(l, flags), 4);
            mstart++;
        }
    }
    free(by);
}

static void emit_runtime_globals(IrModule *mod, Analyzed *a) {
    Program *prog = a->prog;
    int nclasses = prog->nextClassId;
    int nifaces = prog->nextIfaceId;
    IfaceDecl **by = ifaces_by_id(prog, nifaces);
    int nmems = 0;
    for (int i = 0; i < nifaces; i++) {
        IfaceDecl *iface = by[i];
        if (!iface) continue;
        for (int j = 0; j < iface->members.len; j++) {
            IfaceMember *m = iface->members.data[j];
            if (!m->isMethod && m->ann) ann_table_intern(&a->anns, m->ann);
            nmems++;
        }
    }
    free(by);
    for (int i = 0; i < a->functions.len; i++) {
        FnNode *f = a->functions.data[i];
        if (!f || !f->info) continue;
        for (int k = 0; k < f->info->entryChecks.len; k++) {
            Param *p = f->info->entryChecks.data[k];
            if (p && p->ann) ann_table_intern(&a->anns, p->ann);
        }
    }

    ir_module_global(mod, "tandem_exception_flag", 4, 4, false, false, NULL, 0);
    uint64_t undef = V_UNDEF_V;
    ir_module_global(mod, "tandem_exception_value", 8, 8, false, false, &undef, 8);
    ir_module_global(mod, "tandem_here_line", 4, 4, false, false, NULL, 0);
    ir_module_global(mod, "tandem_here_col", 4, 4, false, false, NULL, 0);
    ir_module_global(mod, "tandem_here_file", 8, 8, false, false, NULL, 0);
    ir_module_global(mod, "tandem_frame_top", 8, 8, false, false, NULL, 0);
    ir_module_global(mod, "tandem_exc_line", 4, 4, false, false, NULL, 0);
    ir_module_global(mod, "tandem_exc_col", 4, 4, false, false, NULL, 0);
    ir_module_global(mod, "tandem_exc_file", 8, 8, false, false, NULL, 0);
    int nmods = prog->modules.len;
    ir_module_global(mod, "tandem_modulepaths",
                     (uint64_t)(nmods > 0 ? nmods : 1) * 8, 8, false, false, NULL, 0);
    ir_module_global(mod, "tandem_nsfns",
                     (uint64_t)(nmods > 0 ? nmods : 1) * 8, 8, false, false, NULL, 0);
    ir_module_global(mod, "tandem_ifacenames",
                     (uint64_t)(nifaces > 0 ? nifaces : 1) * 8, 8, false, false, NULL, 0);
    ir_module_global(mod, "tandem_ifacemems",
                     (uint64_t)(nmems > 0 ? nmems : 1) * 16, 8, false, false, NULL, 0);
    ir_module_global(mod, "tandem_ifacerange",
                     (uint64_t)(nifaces > 0 ? nifaces : 1) * 8, 4, false, false, NULL, 0);
    ir_module_global(mod, "tandem_classrefs",
                     (uint64_t)(nclasses > 0 ? nclasses : 1) * 8, 8, false, false, NULL, 0);

    for (int i = 0; i < prog->modules.len; i++) {
        Module *m = prog->modules.data[i];
        char nm[32];
        snprintf(nm, sizeof nm, "ns_%d", m ? m->id : i);
        ir_module_global(mod, ir_strdup(mod, nm), 8, 8, false, false, NULL, 0);
    }
    for (int k = 0; k < nclasses; k++) {
        char nm[32];
        snprintf(nm, sizeof nm, "cls_%d", k);
        ir_module_global(mod, ir_strdup(mod, nm), 8, 8, false, false, NULL, 0);
    }

}

static void emit_ann_tables(IrModule *mod, Analyzed *a) {
    int nann = a->anns.nodes.len;
    size_t abytes = (size_t)(nann > 0 ? nann : 1) * 16;
    uint8_t *ainit = (uint8_t *)calloc(abytes, 1);
    if (nann == 0) {
        AnnNode dummy = {7, 0, 0, 0};
        memcpy(ainit, &dummy, 16);
    } else {
        for (int i = 0; i < nann; i++) {
            AnnNode *n = &a->anns.nodes.data[i];
            int32_t vals[4] = {n->kind, n->a, n->b, n->pad};
            memcpy(ainit + (size_t)i * 16, vals, 16);
        }
    }
    ir_module_global(mod, "tandem_anns", abytes, 4, true, false, ainit,
                     (uint32_t)abytes);
    free(ainit);
    int nparam = a->anns.params.len;
    size_t pbytes = (size_t)(nparam > 0 ? nparam : 1) * 4;
    uint8_t *pinit = (uint8_t *)calloc(pbytes, 1);
    if (nparam == 0) {
        int32_t v = -1;
        memcpy(pinit, &v, 4);
    } else {
        for (int i = 0; i < nparam; i++) {
            int32_t v = a->anns.params.data[i];
            memcpy(pinit + (size_t)i * 4, &v, 4);
        }
    }
    ir_module_global(mod, "tandem_annparams", pbytes, 4, true, false, pinit,
                     (uint32_t)pbytes);
    free(pinit);
}

// One wrapper per exported function, under the name the C runtime calls. The
// wrapper builds the exported closure over the module's own globals and goes
// through `tandem_call`, so argument checking and defaults match a Tandem call.
static void lower_runtime_export_wrappers(L *l, DynSurface *surface, const char *tag) {
    IrModule *mod = l->mod;
    for (int i = 0; i < dyn_surface_len(surface); i++) {
        DynExport *e = dyn_surface_at(surface, i);
        char name[256];
        snprintf(name, sizeof name, "tdm_export_rt_%s_%s", tag, dyn_export_name(e));
        IrType pt[8] = {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64,
                        IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64};
        IrSig *sig = ir_sig(mod, IR_T_I64, 8, pt, false);
        IrFunc *wf = ir_module_func(mod, ir_strdup(mod, name), sig, false);

        IrFunc *sav_f = l->f;
        IrBuilder sav_b = l->b;
        Var *sav_vars = l->vars;
        int sav_nvars = l->nvars, sav_capvars = l->capvars;
        int sav_nloops = l->nloops;
        IrType sav_ret = l->ret;
        bool sav_term = l->terminated;
        bool sav_has_this = l->has_this;
        int sav_ncatch = l->ncatch;
        bool sav_is_entry = l->is_entry;
        EhState *sav_eh = l->eh;
        EhHost sav_ehhost = l->ehhost;
        IrVal sav_frame = l->frame_slot;
        bool sav_frame_pushed = l->frame_pushed;

        l->f = wf;
        l->vars = NULL;
        l->nvars = l->capvars = 0;
        l->nloops = 0;
        l->ncatch = 0;
        l->has_this = false;
        l->ret = IR_T_I64;
        l->terminated = false;
        l->is_entry = false;
        l->frame_pushed = false;
        ir_builder_init(&l->b, mod, wf);
        IrBlock *entry = ir_func_entry(wf);
        ir_builder_at(&l->b, entry);
        install_globals(l);
        if (dyn_export_is_fn(e)) {
            FnNode *target = dyn_export_fn(e);
            IrVal fnv = emit_closure_value(l, target);
            IrVal buf = entry_alloca(l, 48, 8);
            for (int k = 0; k < 6; k++) {
                IrVal slot = emit_inst(l, ir_gep_const(&l->b, buf, k * 8));
                ir_store(&l->b, slot, (IrVal)(2 + k), 8);
            }
            IrVal args[5] = {fnv, (IrVal)1, buf, i32_const(l, 0), i32_const(l, 0)};
            IrType cpt[5] = {IR_T_I64, IR_T_I32, IR_T_PTR, IR_T_I32, IR_T_I32};
            IrVal r = rt_call(l, "tandem_call", IR_T_I64, cpt, args, 5);
            ir_ret(&l->b, r);
        } else {
            Sym *s = dyn_export_sym(e);
            char gname[64];
            snprintf(gname, sizeof gname, ".Lg%d", s ? s->id : -1);
            IrVal addr = emit_inst(l, ir_global_addr(&l->b, ir_strdup(mod, gname)));
            IrVal v = emit_inst(l, ir_load(&l->b, addr, IR_T_I64, 8));
            ir_ret(&l->b, v);
        }

        l->f = sav_f;
        l->b = sav_b;
        l->vars = sav_vars;
        l->nvars = sav_nvars;
        l->capvars = sav_capvars;
        l->nloops = sav_nloops;
        l->ret = sav_ret;
        l->terminated = sav_term;
        l->has_this = sav_has_this;
        l->ncatch = sav_ncatch;
        l->is_entry = sav_is_entry;
        l->eh = sav_eh;
        l->ehhost = sav_ehhost;
        l->frame_slot = sav_frame;
        l->frame_pushed = sav_frame_pushed;
    }
}

// The runtime module's load entry, called by the C twin before each dispatch.
// It runs the module's top-level initialiser exactly once.
static void lower_runtime_loader(L *l, const char *tag, const char *init_name,
                                 IrSig *init_sig) {
    IrModule *mod = l->mod;
    char flag[128], loader[128];
    snprintf(flag, sizeof flag, "tdm_loaded_rt_%s", tag);
    snprintf(loader, sizeof loader, "tdm_rt_%s_load", tag);
    if (!ir_module_find_global(mod, flag))
        ir_module_global(mod, ir_strdup(mod, flag), 8, 8, false, false, NULL, 0)
            ->is_internal = true;
    IrSig *lsig = ir_sig0(mod, IR_T_I64);
    IrFunc *lf = ir_module_func(mod, ir_strdup(mod, loader), lsig, false);

    IrFunc *sav_f = l->f;
    IrBuilder sav_b = l->b;
    Var *sav_vars = l->vars;
    int sav_nvars = l->nvars, sav_capvars = l->capvars;
    int sav_nloops = l->nloops;
    IrType sav_ret = l->ret;
    bool sav_term = l->terminated;
    bool sav_has_this = l->has_this;
    int sav_ncatch = l->ncatch;
    bool sav_is_entry = l->is_entry;
    EhState *sav_eh = l->eh;
    EhHost sav_ehhost = l->ehhost;
    IrVal sav_frame = l->frame_slot;
    bool sav_frame_pushed = l->frame_pushed;

    l->f = lf;
    l->vars = NULL;
    l->nvars = l->capvars = 0;
    l->nloops = 0;
    l->ncatch = 0;
    l->has_this = false;
    l->ret = IR_T_I64;
    l->terminated = false;
    l->is_entry = false;
    l->frame_pushed = false;
    ir_builder_init(&l->b, mod, lf);
    IrBlock *entry = ir_func_entry(lf);
    ir_builder_at(&l->b, entry);
    IrVal faddr = emit_inst(l, ir_global_addr(&l->b, ir_strdup(mod, flag)));
    IrVal was = emit_inst(l, ir_load(&l->b, faddr, IR_T_I64, 8));
    IrVal zero = emit_inst(l, ir_const_int(&l->b, IR_T_I64, 0));
    IrVal seen = emit_inst(l, ir_icmp(&l->b, IR_ICMP_NE, was, zero));
    IrBlock *done = ir_block_new(lf, "done");
    IrBlock *run = ir_block_new(lf, "run");
    ir_condbr(&l->b, seen, done, run);
    ir_builder_at(&l->b, run);
    IrVal one = emit_inst(l, ir_const_int(&l->b, IR_T_I64, 1));
    ir_store(&l->b, faddr, one, 8);
    ir_call(&l->b, init_name, init_sig, NULL, 0, 0);
    ir_br(&l->b, done);
    ir_builder_at(&l->b, done);
    ir_ret(&l->b, emit_inst(l, ir_const_int(&l->b, IR_T_I64, 0)));

    l->f = sav_f;
    l->b = sav_b;
    l->vars = sav_vars;
    l->nvars = sav_nvars;
    l->capvars = sav_capvars;
    l->nloops = sav_nloops;
    l->ret = sav_ret;
    l->terminated = sav_term;
    l->has_this = sav_has_this;
    l->ncatch = sav_ncatch;
    l->is_entry = sav_is_entry;
    l->eh = sav_eh;
    l->ehhost = sav_ehhost;
    l->frame_slot = sav_frame;
    l->frame_pushed = sav_frame_pushed;
}

static IrVal ns_global_value(L *l, Module *m) {
    char nm[32];
    snprintf(nm, sizeof nm, "ns_%d", m ? m->id : 0);
    IrVal addr = emit_inst(l, ir_global_addr(&l->b, ir_strdup(l->mod, nm)));
    return emit_inst(l, ir_load(&l->b, addr, IR_T_I64, 8));
}

static void emit_ns_placeholders(L *l) {
    Program *prog = l->an->prog;
    for (int i = 0; i < prog->modules.len; i++) {
        Module *m = prog->modules.data[i];
        IrVal obj = rt_call(l, "tandem_objmap_new", IR_T_I64, NULL, NULL, 0);
        char nm[32];
        snprintf(nm, sizeof nm, "ns_%d", m ? m->id : i);
        IrVal addr = emit_inst(l, ir_global_addr(&l->b, ir_strdup(l->mod, nm)));
        ir_store(&l->b, addr, obj, 8);
    }
}

static IrVal module_export_value(L *l, Sym *sym, Module *owner) {
    if (!sym) return emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
    if (sym->kind == SYM_MODULE && sym->module) return ns_global_value(l, sym->module);
    if (sym->kind == SYM_FN && sym->fn) return emit_closure_value(l, sym->fn);
    if (sym->kind == SYM_CLASS && sym->cls) {
        if (sym->cls->isNative) {
            if (sym->cls->nativeGlobal) return extern_global_load(l, sym->cls->nativeGlobal);
            return emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
        }
        return class_value(l, sym->cls);
    }
    Var *v = var_find(l, sym->id);
    if (v) return var_read(l, v);
    if (sym->constFn) return emit_closure_value(l, sym->constFn);
    (void)owner;
    return emit_inst(l, ir_const_int(&l->b, IR_T_I64, (int64_t)V_UNDEF_V));
}

static void emit_ns_fill(L *l, Module *m) {
    if (!m) return;
    IrVal obj = ns_global_value(l, m);
    for (int i = 0; i < m->nsExports.len; i++) {
        ExportEntry *e = &m->nsExports.data[i];
        IrVal v = module_export_value(l, e->sym, m);
        IrVal args[3] = {obj, cstring_ptr(l, e->name ? e->name : ""), v};
        IrType pt[3] = {IR_T_I64, IR_T_PTR, IR_T_I64};
        rt_call_void(l, "tandem_objmap_set", pt, args, 3);
    }
}

static void emit_ns_wrapper(L *l, Module *m) {
    IrFunc *sav_f = l->f;
    IrBuilder sav_b = l->b;
    bool sav_term = l->terminated;
    IrType sav_ret = l->ret;
    Var *sav_vars = l->vars;
    int sav_nvars = l->nvars, sav_capvars = l->capvars;
    IrType pt[8] = {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64,
                    IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64};
    IrSig *sig = ir_sig(l->mod, IR_T_I64, 8, pt, false);
    char nm[64];
    snprintf(nm, sizeof nm, "t_modns_%d", m ? m->id : 0);
    IrFunc *wf = ir_module_func(l->mod, ir_strdup(l->mod, nm), sig, false);
    l->f = wf;
    l->vars = NULL;
    l->nvars = l->capvars = 0;
    l->terminated = false;
    l->ret = IR_T_I64;
    ir_builder_init(&l->b, l->mod, wf);
    IrBlock *entry = ir_func_entry(wf);
    ir_builder_at(&l->b, entry);
    IrVal v = ns_global_value(l, m);
    ir_ret(&l->b, v);
    l->f = sav_f;
    l->b = sav_b;
    l->terminated = sav_term;
    l->ret = sav_ret;
    l->vars = sav_vars;
    l->nvars = sav_nvars;
    l->capvars = sav_capvars;
}

static IrModule *lower_program(Analyzed *a, int tier, DynSurface *surface,
                               const char *runtimeTag) {
    bool runtime = runtimeTag != NULL;
    Program *prog = a->prog;
    module_init_order(prog);
    IrModule *mod = ir_module_new();
    if (tier != TIER_CORE && !runtime) emit_runtime_globals(mod, a);
    L l;
    memset(&l, 0, sizeof l);
    l.mod = mod;
    l.an = a;
    l.tier = tier;
    l.std_tier = tier != TIER_CORE;
    l.runtime_module = runtime;
    if (!runtime) mark_program_string_appends(a);

    // Collect module-level initialisers (for constant string folding).
    for (int mi = 0; mi < prog->initOrder.len; mi++) {
        Module *mm = prog->initOrder.data[mi];
        for (int i = 0; i < mm->body.len; i++) {
            Node *st = mm->body.data[i];
            if (st->kind == N_DECL)
                init_add(&l, st->as.decl.sym ? st->as.decl.sym->id : -1,
                         st->as.decl.init);
        }
    }

    // Declare every module-level function first so calls can name them.
    for (int mi = 0; mi < prog->initOrder.len; mi++) {
        Module *mm = prog->initOrder.data[mi];
        for (int i = 0; i < mm->body.len; i++) {
            Node *st = mm->body.data[i];
            if (st->kind == N_FN_DECL && st->as.fnDecl.fn)
                declare_fn(&l, st->as.fnDecl.fn);
        }
    }

    // Module-level globals: one 8-byte cell per top-level declaration.
    for (int mi = 0; mi < prog->initOrder.len; mi++) {
        Module *mm = prog->initOrder.data[mi];
        for (int i = 0; i < mm->body.len; i++) {
            Node *st = mm->body.data[i];
            Sym *s = NULL;
            if (st->kind == N_DECL) s = st->as.decl.sym;
            else if (st->kind == N_CLASS_DECL && st->as.classDecl.cls)
                s = st->as.classDecl.cls->sym;
            if (!s) continue;
            char gname[64];
            snprintf(gname, sizeof gname, ".Lg%d", s->id);
            ir_module_global(mod, ir_strdup(mod, gname), 8, 8, false, false,
                             NULL, 0)->is_internal = true;
            if (l.ngsyms == l.capgsyms) {
                l.capgsyms = l.capgsyms ? l.capgsyms * 2 : 16;
                l.gsyms = (int *)realloc(l.gsyms, (size_t)l.capgsyms * sizeof(int));
            }
            l.gsyms[l.ngsyms++] = s->id;
        }
    }

    // Lower function bodies.
    for (int mi = 0; mi < prog->initOrder.len; mi++) {
        Module *mm = prog->initOrder.data[mi];
        for (int i = 0; i < mm->body.len; i++) {
            Node *st = mm->body.data[i];
            if (st->kind == N_FN_DECL && st->as.fnDecl.fn)
                lower_fn(&l, st->as.fnDecl.fn);
        }
    }

    // The entry function: `tandem_entry` for std (the runtime's TandemFn ABI),
    // `main` for core, or the runtime module's one-time initialiser.
    bool core = tier == TIER_CORE;
    char initname[128];
    const char *entry_name = core ? "tandem_main_body" : "tandem_entry";
    if (runtime) {
        snprintf(initname, sizeof initname, "tdm_init_rt_%s", runtimeTag);
        entry_name = initname;
    }
    IrType ept[8] = {IR_T_I64, IR_T_I32, IR_T_I64, IR_T_I64,
                     IR_T_I64, IR_T_I64, IR_T_I64, IR_T_I64};
    IrSig *esig = (core || runtime) ? ir_sig0(mod, IR_T_VOID)
                                    : ir_sig(mod, IR_T_I64, 8, ept, false);
    IrFunc *ef = ir_module_func(mod, entry_name, esig, false);
    l.f = ef;
    l.nvars = 0;
    l.nloops = 0;
    ir_builder_init(&l.b, mod, ef);
    IrBlock *entry = ir_func_entry(ef);
    ir_builder_at(&l.b, entry);
    l.terminated = false;
    l.ret = IR_T_VOID;
    l.is_entry = true;
    l.runtime_module = runtime;
    l.frame_pushed = false;
    install_globals(&l);
    eh_begin_path(&l, prog->mainModule ? prog->mainModule->path : NULL);
    if (!core && !runtime) {
        emit_gc_roots(&l);
        emit_check_tables(&l);
        emit_ns_placeholders(&l);
    }

    for (int mi = 0; mi < prog->initOrder.len; mi++) {
        Module *mm = prog->initOrder.data[mi];
        for (int i = 0; i < mm->body.len; i++) {
            Node *st = mm->body.data[i];
            if (st->kind == N_FN_DECL || st->kind == N_DECL ||
                st->kind == N_EXTERN_DECL || st->kind == N_EXTERN_MODULE)
                continue;
            declare_locals(&l, st);
        }
    }
    for (int mi = 0; mi < prog->initOrder.len && !l.terminated; mi++) {
        Module *mm = prog->initOrder.data[mi];
        for (int i = 0; i < mm->body.len && !l.terminated; i++) {
            Node *st = mm->body.data[i];
            if (st->kind == N_FN_DECL || st->kind == N_EXTERN_DECL ||
                st->kind == N_EXTERN_MODULE)
                continue;
            emit_stmt(&l, st);
        }
        if (l.std_tier && !l.runtime_module && !l.terminated) emit_ns_fill(&l, mm);
    }
    eh_end(&l);
    if (!cur_block_terminated(&l)) {
        if (core || runtime) ir_ret_void(&l.b);
        else ir_ret(&l.b, emit_inst(&l, ir_const_int(&l.b, IR_T_I64, (int64_t)V_UNDEF_V)));
    }

    if (runtime) {
        lower_runtime_export_wrappers(&l, surface, runtimeTag);
        lower_runtime_loader(&l, runtimeTag, entry_name, esig);
        char loader[128];
        snprintf(loader, sizeof loader, "tdm_rt_%s_load", runtimeTag);
        for (IrFunc *f = mod->funcs; f; f = f->next) {
            if (f->is_decl) continue;
            if (strncmp(f->name, "tdm_export_rt_", 14) == 0) continue;
            if (strcmp(f->name, loader) == 0) continue;
            f->is_internal = true;
        }
    } else if (core) {
        // C entry: call the program's `main` (if any) and return its value.
        IrFunc *mainfn = NULL;
        for (int i = 0; i < prog->mainModule->body.len; i++) {
            Node *st = prog->mainModule->body.data[i];
            if (st->kind == N_FN_DECL && st->as.fnDecl.fn &&
                strcmp(st->as.fnDecl.fn->name, "main") == 0)
                mainfn = fn_find(&l, st->as.fnDecl.fn)
                             ? fn_find(&l, st->as.fnDecl.fn)->irf
                             : NULL;
        }
        IrSig *msig = ir_sig0(mod, IR_T_I32);
        IrFunc *mf = ir_module_func(mod, "main", msig, false);
        l.f = mf;
        l.nvars = 0;
        l.frame_pushed = false;
        ir_builder_init(&l.b, mod, mf);
        IrBlock *mb = ir_func_entry(mf);
        ir_builder_at(&l.b, mb);
        l.terminated = false;
        IrVal rv = emit_inst(&l, ir_const_int(&l.b, IR_T_I32, 0));
        IrInst *initcall = ir_call(&l.b, entry_name, esig, NULL, 0, 0);
        (void)initcall;
        if (mainfn) {
            IrVal r64 = emit_inst(&l, ir_call(&l.b, mainfn->name, mainfn->sig, NULL, 0, 0));
            rv = r64;
            if (mainfn->sig->ret == IR_T_I1) rv = emit_inst(&l, ir_conv(&l.b, IR_ZEXT, r64, IR_T_I32));
            else if (mainfn->sig->ret == IR_T_I64) rv = emit_inst(&l, ir_conv(&l.b, IR_TRUNC, r64, IR_T_I32));
        }
        ir_ret(&l.b, rv);
    }

    if (!core && !runtime) {
        for (int i = 0; i < prog->modules.len; i++)
            emit_ns_wrapper(&l, prog->modules.data[i]);
        emit_ann_tables(mod, a);
    }
    free(l.vars);
    free(l.fns);
    free(l.inits);
    free(l.gsyms);
    for (int i = 0; i < l.nstrs; i++) {
        free(l.str_vals[i]);
        free(l.str_names[i]);
    }
    free(l.str_vals);
    free(l.str_lens);
    free(l.str_names);
    for (int i = 0; i < l.ncstrs; i++) {
        free(l.cstr_vals[i]);
        free(l.cstr_names[i]);
    }
    free(l.cstr_vals);
    free(l.cstr_names);
    for (IrFunc *fn = mod->funcs; fn; fn = fn->next)
        if (!fn->is_decl) ir_remove_unreachable_blocks(fn);
    return mod;
}

IrModule *x64_lower_program(Analyzed *a, int tier) {
    return lower_program(a, tier, NULL, NULL);
}

IrModule *x64_lower_runtime_module(Analyzed *a, DynSurface *surface, const char *tag) {
    return lower_program(a, TIER_STD, surface, tag);
}
