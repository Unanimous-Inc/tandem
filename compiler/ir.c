// Tandem's own typed SSA IR: arena storage, builder, canonical text printer and
// parser. See compiler/ir.h for the contract and the text grammar.

#include "ir.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

// ---- arena ---------------------------------------------------------------

typedef struct IrChunk {
    struct IrChunk *next;
    size_t size;
    size_t used;
    char data[];
} IrChunk;

void *ir_alloc(IrModule *m, size_t size) {
    size = (size + 15u) & ~(size_t)15u;
    if (size == 0) size = 16;
    IrChunk *c = (IrChunk *)m->arena;
    if (!c || c->size - c->used < size) {
        size_t want = 65536;
        while (want < size) want <<= 1;
        c = (IrChunk *)malloc(sizeof(IrChunk) + want);
        if (!c) {
            fprintf(stderr, "tandem: out of memory\n");
            exit(1);
        }
        c->next = (IrChunk *)m->arena;
        c->size = want;
        c->used = 0;
        m->arena = c;
    }
    void *p = c->data + c->used;
    c->used += size;
    memset(p, 0, size);
    return p;
}

void *ir_realloc(IrModule *m, void *p, size_t old_size, size_t new_size) {
    if (new_size <= old_size) return p;
    void *q = ir_alloc(m, new_size);
    if (p && old_size) memcpy(q, p, old_size);
    return q;
}

char *ir_strdup(IrModule *m, const char *s) {
    size_t n = strlen(s);
    char *out = (char *)ir_alloc(m, n + 1);
    memcpy(out, s, n + 1);
    return out;
}

// ---- types, opcodes, predicates -----------------------------------------

static const char *const type_names[IR_T_COUNT] = {
    "void", "i1", "i8", "i16", "i32", "i64", "f64", "ptr",
};

const char *ir_type_name(IrType t) {
    if ((unsigned)t >= IR_T_COUNT) return "?";
    return type_names[t];
}

int ir_type_from_name(const char *s) {
    for (int i = 0; i < IR_T_COUNT; i++)
        if (strcmp(s, type_names[i]) == 0) return i;
    return -1;
}

int ir_type_bits(IrType t) {
    switch (t) {
        case IR_T_I1: return 1;
        case IR_T_I8: return 8;
        case IR_T_I16: return 16;
        case IR_T_I32: return 32;
        case IR_T_I64:
        case IR_T_F64:
        case IR_T_PTR: return 64;
        default: return 0;
    }
}

int ir_type_bytes(IrType t) {
    int bits = ir_type_bits(t);
    return (bits + 7) / 8;
}

int ir_type_align(IrType t) {
    int bytes = ir_type_bytes(t);
    return bytes < 1 ? 1 : bytes;
}

bool ir_type_is_int(IrType t) {
    return t >= IR_T_I1 && t <= IR_T_I64;
}

bool ir_type_is_float(IrType t) { return t == IR_T_F64; }

bool ir_type_is_scalar(IrType t) { return t != IR_T_VOID && (unsigned)t < IR_T_COUNT; }

static const char *const op_names[IR_OP_COUNT] = {
    [IR_CONST] = "const",
    [IR_ADD] = "add", [IR_SUB] = "sub", [IR_MUL] = "mul",
    [IR_SDIV] = "sdiv", [IR_UDIV] = "udiv", [IR_SREM] = "srem", [IR_UREM] = "urem",
    [IR_AND] = "and", [IR_OR] = "or", [IR_XOR] = "xor",
    [IR_SHL] = "shl", [IR_LSHR] = "lshr", [IR_ASHR] = "ashr",
    [IR_FADD] = "fadd", [IR_FSUB] = "fsub", [IR_FMUL] = "fmul",
    [IR_FDIV] = "fdiv", [IR_FREM] = "frem",
    [IR_NEG] = "neg", [IR_FNEG] = "fneg",
    [IR_ICMP] = "icmp", [IR_FCMP] = "fcmp",
    [IR_TRUNC] = "trunc", [IR_ZEXT] = "zext", [IR_SEXT] = "sext",
    [IR_SITOFP] = "sitofp", [IR_UITOFP] = "uitofp",
    [IR_FPTOSI] = "fptosi", [IR_FPTOUI] = "fptoui",
    [IR_INTOP] = "inttoptr", [IR_PTRTOI] = "ptrtoint", [IR_BITCAST] = "bitcast",
    [IR_ALLOCA] = "alloca", [IR_LOAD] = "load", [IR_STORE] = "store",
    [IR_GEP] = "gep", [IR_GLOBAL] = "global",
    [IR_MEMCPY] = "memcpy", [IR_MEMSET] = "memset",
    [IR_BR] = "br", [IR_CONDBR] = "condbr", [IR_SWITCH] = "switch",
    [IR_RET] = "ret", [IR_UNREACHABLE] = "unreachable", [IR_PHI] = "phi",
    [IR_CALL] = "call", [IR_CALLI] = "calli",
};

const char *ir_op_name(IrOp op) {
    if ((unsigned)op >= IR_OP_COUNT || !op_names[op]) return "?";
    return op_names[op];
}

int ir_op_from_name(const char *s) {
    for (int i = 0; i < IR_OP_COUNT; i++)
        if (op_names[i] && strcmp(s, op_names[i]) == 0) return i;
    return -1;
}

bool ir_op_is_terminator(IrOp op) {
    return op == IR_BR || op == IR_CONDBR || op == IR_SWITCH || op == IR_RET ||
           op == IR_UNREACHABLE;
}

bool ir_op_is_binary(IrOp op) {
    return (op >= IR_ADD && op <= IR_FREM);
}

bool ir_op_is_float_binary(IrOp op) {
    return op >= IR_FADD && op <= IR_FREM;
}

bool ir_op_is_conversion(IrOp op) {
    return (op >= IR_TRUNC && op <= IR_PTRTOI) || op == IR_BITCAST;
}

bool ir_op_has_result(IrOp op) {
    switch (op) {
        case IR_STORE: case IR_MEMCPY: case IR_MEMSET:
        case IR_BR: case IR_CONDBR: case IR_SWITCH: case IR_RET: case IR_UNREACHABLE:
            return false;
        default:
            return true;
    }
}

static const char *const pred_names[IR_PRED_COUNT] = {
    [IR_ICMP_EQ] = "eq", [IR_ICMP_NE] = "ne",
    [IR_ICMP_SLT] = "slt", [IR_ICMP_SLE] = "sle",
    [IR_ICMP_SGT] = "sgt", [IR_ICMP_SGE] = "sge",
    [IR_ICMP_ULT] = "ult", [IR_ICMP_ULE] = "ule",
    [IR_ICMP_UGT] = "ugt", [IR_ICMP_UGE] = "uge",
    [IR_FCMP_OEQ] = "oeq", [IR_FCMP_ONE] = "one",
    [IR_FCMP_OLT] = "olt", [IR_FCMP_OLE] = "ole",
    [IR_FCMP_OGT] = "ogt", [IR_FCMP_OGE] = "oge",
    [IR_FCMP_UEQ] = "ueq", [IR_FCMP_UNE] = "une",
    [IR_FCMP_ULT] = "ult", [IR_FCMP_ULE] = "ule",
    [IR_FCMP_UGT] = "ugt", [IR_FCMP_UGE] = "uge",
    [IR_FCMP_ORD] = "ord", [IR_FCMP_UNO] = "uno",
};

const char *ir_pred_name(IrPred p) {
    if ((unsigned)p >= IR_PRED_COUNT) return "?";
    return pred_names[p];
}

int ir_icmp_pred_from_name(const char *s) {
    for (int i = IR_ICMP_EQ; i <= IR_ICMP_UGE; i++)
        if (strcmp(s, pred_names[i]) == 0) return i;
    return -1;
}

int ir_fcmp_pred_from_name(const char *s) {
    for (int i = IR_FCMP_OEQ; i <= IR_FCMP_UNO; i++)
        if (strcmp(s, pred_names[i]) == 0) return i;
    return -1;
}

int ir_pred_from_name(const char *s) {
    int p = ir_icmp_pred_from_name(s);
    return p >= 0 ? p : ir_fcmp_pred_from_name(s);
}

// ---- module, signatures, functions, globals ------------------------------

IrModule *ir_module_new(void) {
    IrModule *m = (IrModule *)calloc(1, sizeof *m);
    if (!m) {
        fprintf(stderr, "tandem: out of memory\n");
        exit(1);
    }
    return m;
}

void ir_module_free(IrModule *m) {
    if (!m) return;
    IrChunk *c = (IrChunk *)m->arena;
    while (c) {
        IrChunk *next = c->next;
        free(c);
        c = next;
    }
    free(m);
}

IrSig *ir_sig(IrModule *m, IrType ret, uint32_t nparams, const IrType *params,
              bool variadic) {
    IrSig *sig = (IrSig *)ir_alloc(m, sizeof *sig);
    sig->ret = ret;
    sig->nparams = nparams;
    sig->variadic = variadic;
    if (nparams) {
        sig->params = (IrType *)ir_alloc(m, (size_t)nparams * sizeof(IrType));
        memcpy(sig->params, params, (size_t)nparams * sizeof(IrType));
    }
    return sig;
}

IrSig *ir_sig0(IrModule *m, IrType ret) { return ir_sig(m, ret, 0, NULL, false); }

static IrFunc *func_new(IrModule *m, const char *name, IrSig *sig, bool is_decl) {
    IrFunc *f = (IrFunc *)ir_alloc(m, sizeof *f);
    f->name = ir_strdup(m, name);
    f->sig = sig;
    f->mod = m;
    f->is_decl = is_decl;
    f->nparams = sig ? sig->nparams : 0;
    if (m->funcs_tail)
        m->funcs_tail->next = f;
    else
        m->funcs = f;
    m->funcs_tail = f;
    return f;
}

static void func_define_values(IrFunc *f) {
    if (f->values) return;
    IrModule *m = f->mod;
    uint32_t n = f->sig ? f->sig->nparams : 0;
    f->nparams = n;
    if (!n) return;
    f->params = (IrVal *)ir_alloc(m, (size_t)n * sizeof(IrVal));
    f->values = (IrValInfo *)ir_alloc(m, (size_t)n * sizeof(IrValInfo));
    for (uint32_t i = 0; i < n; i++) {
        f->params[i] = i;
        f->values[i].type = f->sig->params[i];
        f->values[i].def = NULL;
        f->values[i].block = NULL;
    }
    f->nvalues = n;
    f->cap_values = n;
}

IrFunc *ir_module_find_func(const IrModule *m, const char *name) {
    for (IrFunc *f = m->funcs; f; f = f->next)
        if (strcmp(f->name, name) == 0) return f;
    return NULL;
}

IrFunc *ir_module_declare(IrModule *m, const char *name, IrSig *sig) {
    IrFunc *f = ir_module_find_func(m, name);
    if (f) return f;
    return func_new(m, name, sig, true);
}

IrFunc *ir_module_func(IrModule *m, const char *name, IrSig *sig, bool is_internal) {
    IrFunc *f = ir_module_find_func(m, name);
    if (f) {
        if (f->is_decl) {
            f->is_decl = false;
            if (sig) f->sig = sig;
            f->nparams = f->sig ? f->sig->nparams : 0;
            func_define_values(f);
        }
        f->is_internal = is_internal;
        return f;
    }
    f = func_new(m, name, sig, false);
    f->is_internal = is_internal;
    func_define_values(f);
    return f;
}

IrGlobal *ir_module_find_global(const IrModule *m, const char *name) {
    for (IrGlobal *g = m->globals; g; g = g->next)
        if (strcmp(g->name, name) == 0) return g;
    return NULL;
}

IrGlobal *ir_module_global(IrModule *m, const char *name, uint64_t size,
                           uint32_t align, bool is_const, bool is_extern,
                           const void *init, uint32_t init_len) {
    IrGlobal *g = ir_module_find_global(m, name);
    if (!g) {
        g = (IrGlobal *)ir_alloc(m, sizeof *g);
        g->name = ir_strdup(m, name);
        if (m->globals_tail)
            m->globals_tail->next = g;
        else
            m->globals = g;
        m->globals_tail = g;
    }
    g->size = size;
    g->align = align ? align : 1;
    g->is_const = is_const;
    g->is_extern = is_extern;
    g->ptr_init = NULL;
    if (init && init_len) {
        uint8_t *copy = (uint8_t *)ir_alloc(m, init_len);
        memcpy(copy, init, init_len);
        g->init = copy;
        g->init_len = init_len;
    } else {
        g->init = NULL;
        g->init_len = 0;
    }
    return g;
}

// ---- blocks --------------------------------------------------------------

static void func_append_block(IrFunc *f, IrBlock *b) {
    if (f->nblocks == f->cap_blocks) {
        uint32_t old_cap = f->cap_blocks;
        f->cap_blocks = old_cap ? old_cap * 2 : 8;
        f->blocks = (IrBlock **)ir_realloc(
            f->mod, f->blocks, (size_t)old_cap * sizeof(IrBlock *),
            (size_t)f->cap_blocks * sizeof(IrBlock *));
    }
    b->id = (int)f->nblocks;
    b->func = f;
    f->blocks[f->nblocks++] = b;
}

IrBlock *ir_block_new(IrFunc *f, const char *label) {
    IrBlock *b = (IrBlock *)ir_alloc(f->mod, sizeof *b);
    if (label) {
        b->label = ir_strdup(f->mod, label);
    } else {
        char buf[32];
        if (f->nblocks == 0)
            snprintf(buf, sizeof buf, "entry");
        else
            snprintf(buf, sizeof buf, "bb%u", f->nblocks);
        b->label = ir_strdup(f->mod, buf);
    }
    func_append_block(f, b);
    return b;
}

IrBlock *ir_func_entry(const IrFunc *f) {
    return f && f->nblocks ? f->blocks[0] : NULL;
}

IrBlock *ir_block_find(const IrFunc *f, const char *label) {
    for (uint32_t i = 0; i < f->nblocks; i++)
        if (strcmp(f->blocks[i]->label, label) == 0) return f->blocks[i];
    return NULL;
}

uint32_t ir_block_succs(const IrBlock *b, IrBlock **out, uint32_t cap) {
    IrBlock *tmp[64];
    uint32_t n = 0;
    IrBlock **succs = tmp;
    IrBlock **heap = NULL;
    const IrInst *term = b->last;
    if (!term) return 0;
    uint32_t max = 2;
    if (term->op == IR_SWITCH) max = term->u.sw.ncases + 1;
    if (max > 64) {
        heap = (IrBlock **)malloc((size_t)max * sizeof(IrBlock *));
        if (!heap) return 0;
        succs = heap;
    }
    if (term->op == IR_BR) {
        succs[n++] = term->u.br.dest;
    } else if (term->op == IR_CONDBR) {
        succs[n++] = term->u.condbr.t;
        if (term->u.condbr.f != term->u.condbr.t) succs[n++] = term->u.condbr.f;
    } else if (term->op == IR_SWITCH) {
        succs[n++] = term->u.sw.def;
        for (uint32_t i = 0; i < term->u.sw.ncases; i++) {
            IrBlock *d = term->u.sw.cases[i].dest;
            bool seen = false;
            for (uint32_t j = 0; j < n; j++)
                if (succs[j] == d) {
                    seen = true;
                    break;
                }
            if (!seen) succs[n++] = d;
        }
    }
    uint32_t total = n;
    for (uint32_t i = 0; i < n && i < cap; i++) out[i] = succs[i];
    free(heap);
    return total;
}

static bool block_targets(const IrBlock *p, const IrBlock *b) {
    const IrInst *t = p->last;
    if (!t) return false;
    switch (t->op) {
        case IR_BR:
            return t->u.br.dest == b;
        case IR_CONDBR:
            return t->u.condbr.t == b || t->u.condbr.f == b;
        case IR_SWITCH:
            if (t->u.sw.def == b) return true;
            for (uint32_t i = 0; i < t->u.sw.ncases; i++)
                if (t->u.sw.cases[i].dest == b) return true;
            return false;
        default:
            return false;
    }
}

static int func_block_index(const IrFunc *f, const IrBlock *b) {
    if (!b) return -1;
    for (uint32_t i = 0; i < f->nblocks; i++)
        if (f->blocks[i] == b) return (int)i;
    return -1;
}

uint32_t ir_remove_unreachable_blocks(IrFunc *f) {
    if (!f || f->is_decl || f->nblocks <= 1) return 0;
    uint32_t n = f->nblocks;
    bool *reach = (bool *)calloc(n, sizeof *reach);
    uint32_t *stack = (uint32_t *)malloc((size_t)n * sizeof *stack);
    if (!reach || !stack) {
        free(reach);
        free(stack);
        return 0;
    }
    uint32_t sp = 0;
    reach[0] = true;
    stack[sp++] = 0;
    while (sp) {
        uint32_t bi = stack[--sp];
        uint32_t ns = ir_block_succs(f->blocks[bi], NULL, 0);
        if (!ns) continue;
        IrBlock **succ = (IrBlock **)malloc((size_t)ns * sizeof *succ);
        if (!succ) {
            free(reach);
            free(stack);
            return 0;
        }
        ir_block_succs(f->blocks[bi], succ, ns);
        for (uint32_t i = 0; i < ns; i++) {
            int di = func_block_index(f, succ[i]);
            if (di >= 0 && !reach[di]) {
                reach[di] = true;
                stack[sp++] = (uint32_t)di;
            }
        }
        free(succ);
    }
    bool any_gone = false;
    for (uint32_t i = 0; i < n; i++)
        if (!reach[i]) any_gone = true;
    if (!any_gone) {
        free(reach);
        free(stack);
        return 0;
    }
    uint32_t removed = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (reach[i]) continue;
        IrBlock *b = f->blocks[i];
        while (b->first) {
            ir_inst_remove(b->first);
            removed++;
        }
        b->func = NULL;
        b->id = -1;
    }
    uint32_t w = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (!reach[i]) continue;
        f->blocks[w++] = f->blocks[i];
    }
    f->nblocks = w;
    for (uint32_t i = 0; i < w; i++) f->blocks[i]->id = (int)i;
    for (uint32_t i = 0; i < w; i++) {
        IrBlock *b = f->blocks[i];
        for (IrInst *in = b->first; in; in = in->next) {
            if (in->op != IR_PHI) continue;
            uint32_t m = 0;
            for (uint32_t k = 0; k < in->u.phi.narms; k++) {
                IrBlock *pb = in->u.phi.arms[k].block;
                if (pb && pb->func == f && pb->id >= 0 &&
                    (uint32_t)pb->id < w)
                    in->u.phi.arms[m++] = in->u.phi.arms[k];
            }
            in->u.phi.narms = m;
        }
    }
    free(reach);
    free(stack);
    return removed;
}

uint32_t ir_block_preds(const IrFunc *f, const IrBlock *b, IrBlock **out,
                        uint32_t cap) {
    uint32_t total = 0;
    for (uint32_t i = 0; i < f->nblocks; i++) {
        IrBlock *p = f->blocks[i];
        if (!block_targets(p, b)) continue;
        if (total < cap) out[total] = p;
        total++;
    }
    return total;
}

// ---- value queries -------------------------------------------------------

IrType ir_val_type(const IrFunc *f, IrVal v) {
    if (!f || v >= f->nvalues) return IR_T_VOID;
    return f->values[v].type;
}

const IrInst *ir_val_def(const IrFunc *f, IrVal v) {
    if (!f || v >= f->nvalues) return NULL;
    return f->values[v].def;
}

IrBlock *ir_val_block(const IrFunc *f, IrVal v) {
    if (!f || v >= f->nvalues) return NULL;
    return f->values[v].block;
}

bool ir_val_is_param(const IrFunc *f, IrVal v) {
    return f && v < f->nvalues && f->values[v].def == NULL;
}

// ---- instruction lists ---------------------------------------------------

void ir_inst_append(IrBlock *b, IrInst *i) {
    i->block = b;
    i->prev = b->last;
    i->next = NULL;
    if (b->last)
        b->last->next = i;
    else
        b->first = i;
    b->last = i;
    b->ninst++;
}

void ir_inst_insert_before(IrBlock *b, IrInst *before, IrInst *i) {
    if (!before) {
        ir_inst_append(b, i);
        return;
    }
    i->block = b;
    i->next = before;
    i->prev = before->prev;
    if (before->prev)
        before->prev->next = i;
    else
        b->first = i;
    before->prev = i;
    b->ninst++;
}

void ir_inst_insert_after(IrBlock *b, IrInst *after, IrInst *i) {
    if (!after) {
        ir_inst_append(b, i);
        return;
    }
    i->block = b;
    i->prev = after;
    i->next = after->next;
    if (after->next)
        after->next->prev = i;
    else
        b->last = i;
    after->next = i;
    b->ninst++;
}

void ir_inst_remove(IrInst *i) {
    IrBlock *b = i->block;
    if (!b) return;
    if (i->prev)
        i->prev->next = i->next;
    else
        b->first = i->next;
    if (i->next)
        i->next->prev = i->prev;
    else
        b->last = i->prev;
    if (b->ninst) b->ninst--;
    i->block = NULL;
    i->prev = NULL;
    i->next = NULL;
}

// ---- operands ------------------------------------------------------------

static uint32_t put_operand(IrVal *out, uint32_t cap, uint32_t n, IrVal v) {
    if (v != IR_NOVAL && n < cap) out[n] = v;
    return v != IR_NOVAL ? n + 1 : n;
}

uint32_t ir_inst_operands(const IrInst *i, IrVal *out, uint32_t cap) {
    uint32_t n = 0;
    switch (i->op) {
        case IR_CONST: case IR_ALLOCA: case IR_GLOBAL:
        case IR_BR: case IR_UNREACHABLE:
            break;
        case IR_NEG: case IR_FNEG:
            n = put_operand(out, cap, n, i->u.bin.a);
            break;
        case IR_TRUNC: case IR_ZEXT: case IR_SEXT: case IR_SITOFP:
        case IR_UITOFP: case IR_FPTOSI: case IR_FPTOUI: case IR_INTOP:
        case IR_PTRTOI: case IR_BITCAST:
            n = put_operand(out, cap, n, i->u.conv.v);
            break;
        case IR_ADD: case IR_SUB: case IR_MUL: case IR_SDIV: case IR_UDIV:
        case IR_SREM: case IR_UREM: case IR_AND: case IR_OR: case IR_XOR:
        case IR_SHL: case IR_LSHR: case IR_ASHR: case IR_FADD: case IR_FSUB:
        case IR_FMUL: case IR_FDIV: case IR_FREM:
            n = put_operand(out, cap, n, i->u.bin.a);
            n = put_operand(out, cap, n, i->u.bin.b);
            break;
        case IR_ICMP: case IR_FCMP:
            n = put_operand(out, cap, n, i->u.cmp.a);
            n = put_operand(out, cap, n, i->u.cmp.b);
            break;
        case IR_LOAD:
            n = put_operand(out, cap, n, i->u.load.ptr);
            break;
        case IR_STORE:
            n = put_operand(out, cap, n, i->u.store.ptr);
            n = put_operand(out, cap, n, i->u.store.val);
            break;
        case IR_GEP:
            n = put_operand(out, cap, n, i->u.gep.base);
            n = put_operand(out, cap, n, i->u.gep.off);
            break;
        case IR_MEMCPY:
            n = put_operand(out, cap, n, i->u.memcpy.dst);
            n = put_operand(out, cap, n, i->u.memcpy.src);
            n = put_operand(out, cap, n, i->u.memcpy.len);
            break;
        case IR_MEMSET:
            n = put_operand(out, cap, n, i->u.memset.dst);
            n = put_operand(out, cap, n, i->u.memset.val);
            n = put_operand(out, cap, n, i->u.memset.len);
            break;
        case IR_CONDBR:
            n = put_operand(out, cap, n, i->u.condbr.cond);
            break;
        case IR_SWITCH:
            n = put_operand(out, cap, n, i->u.sw.val);
            break;
        case IR_RET:
            n = put_operand(out, cap, n, i->u.ret.val);
            break;
        case IR_PHI:
            for (uint32_t k = 0; k < i->u.phi.narms; k++)
                n = put_operand(out, cap, n, i->u.phi.arms[k].val);
            break;
        case IR_CALL:
            for (uint32_t k = 0; k < i->u.call.nargs; k++)
                n = put_operand(out, cap, n, i->u.call.args[k]);
            break;
        case IR_CALLI:
            n = put_operand(out, cap, n, i->u.call.callee_val);
            for (uint32_t k = 0; k < i->u.call.nargs; k++)
                n = put_operand(out, cap, n, i->u.call.args[k]);
            break;
        default:
            break;
    }
    return n;
}

static uint32_t repl(IrVal *slot, IrVal old, IrVal r) {
    if (*slot == old) {
        *slot = r;
        return 1;
    }
    return 0;
}

uint32_t ir_inst_replace_operand(IrInst *i, IrVal old, IrVal r) {
    uint32_t n = 0;
    switch (i->op) {
        case IR_CONST: case IR_ALLOCA: case IR_GLOBAL:
        case IR_BR: case IR_UNREACHABLE:
            break;
        case IR_NEG: case IR_FNEG:
            n += repl(&i->u.bin.a, old, r);
            break;
        case IR_TRUNC: case IR_ZEXT: case IR_SEXT: case IR_SITOFP:
        case IR_UITOFP: case IR_FPTOSI: case IR_FPTOUI: case IR_INTOP:
        case IR_PTRTOI: case IR_BITCAST:
            n += repl(&i->u.conv.v, old, r);
            break;
        case IR_ADD: case IR_SUB: case IR_MUL: case IR_SDIV: case IR_UDIV:
        case IR_SREM: case IR_UREM: case IR_AND: case IR_OR: case IR_XOR:
        case IR_SHL: case IR_LSHR: case IR_ASHR: case IR_FADD: case IR_FSUB:
        case IR_FMUL: case IR_FDIV: case IR_FREM:
            n += repl(&i->u.bin.a, old, r);
            n += repl(&i->u.bin.b, old, r);
            break;
        case IR_ICMP: case IR_FCMP:
            n += repl(&i->u.cmp.a, old, r);
            n += repl(&i->u.cmp.b, old, r);
            break;
        case IR_LOAD:
            n += repl(&i->u.load.ptr, old, r);
            break;
        case IR_STORE:
            n += repl(&i->u.store.ptr, old, r);
            n += repl(&i->u.store.val, old, r);
            break;
        case IR_GEP:
            n += repl(&i->u.gep.base, old, r);
            n += repl(&i->u.gep.off, old, r);
            break;
        case IR_MEMCPY:
            n += repl(&i->u.memcpy.dst, old, r);
            n += repl(&i->u.memcpy.src, old, r);
            n += repl(&i->u.memcpy.len, old, r);
            break;
        case IR_MEMSET:
            n += repl(&i->u.memset.dst, old, r);
            n += repl(&i->u.memset.val, old, r);
            n += repl(&i->u.memset.len, old, r);
            break;
        case IR_CONDBR:
            n += repl(&i->u.condbr.cond, old, r);
            break;
        case IR_SWITCH:
            n += repl(&i->u.sw.val, old, r);
            break;
        case IR_RET:
            n += repl(&i->u.ret.val, old, r);
            break;
        case IR_PHI:
            for (uint32_t k = 0; k < i->u.phi.narms; k++)
                n += repl(&i->u.phi.arms[k].val, old, r);
            break;
        case IR_CALL:
            for (uint32_t k = 0; k < i->u.call.nargs; k++)
                n += repl(&i->u.call.args[k], old, r);
            break;
        case IR_CALLI:
            n += repl(&i->u.call.callee_val, old, r);
            for (uint32_t k = 0; k < i->u.call.nargs; k++)
                n += repl(&i->u.call.args[k], old, r);
            break;
        default:
            break;
    }
    return n;
}

// ---- builder -------------------------------------------------------------

void ir_builder_init(IrBuilder *b, IrModule *mod, IrFunc *func) {
    b->mod = mod;
    b->func = func;
    b->block = func && !func->is_decl ? ir_func_entry(func) : NULL;
    if (func && !func->is_decl && !b->block) b->block = ir_block_new(func, NULL);
    b->before = NULL;
    b->failed = false;
}

void ir_builder_at(IrBuilder *b, IrBlock *block) {
    b->block = block;
    b->before = NULL;
}

void ir_builder_before(IrBuilder *b, IrInst *inst) {
    b->block = inst->block;
    b->before = inst;
}

static void value_append(IrModule *m, IrFunc *f, IrValInfo info) {
    if (f->nvalues == f->cap_values) {
        uint32_t old_cap = f->cap_values;
        f->cap_values = old_cap ? old_cap * 2 : 8;
        f->values = (IrValInfo *)ir_realloc(
            m, f->values, (size_t)old_cap * sizeof(IrValInfo),
            (size_t)f->cap_values * sizeof(IrValInfo));
    }
    f->values[f->nvalues++] = info;
}

static IrInst *builder_new(IrBuilder *b, IrOp op, IrType type) {
    if (!b || !b->func || !b->block) {
        if (b) b->failed = true;
        return NULL;
    }
    IrInst *i = (IrInst *)ir_alloc(b->mod, sizeof *i);
    i->op = op;
    i->type = type;
    i->id = IR_NOVAL;
    if (type != IR_T_VOID) {
        IrVal id = (IrVal)b->func->nvalues;
        IrValInfo info = {type, i, b->block};
        value_append(b->mod, b->func, info);
        i->id = id;
    }
    if (b->before && b->before->block == b->block)
        ir_inst_insert_before(b->block, b->before, i);
    else
        ir_inst_append(b->block, i);
    return i;
}

static int64_t masked_int(IrType t, int64_t v) {
    int bits = ir_type_bits(t);
    uint64_t raw = (uint64_t)v;
    if (bits < 64) raw &= ((1ull << bits) - 1);
    int64_t out;
    memcpy(&out, &raw, sizeof out);
    return out;
}

IrInst *ir_const_int(IrBuilder *b, IrType t, int64_t v) {
    IrInst *i = builder_new(b, IR_CONST, t);
    if (!i) return NULL;
    i->u.c.i = masked_int(t, v);
    return i;
}

IrInst *ir_const_bool(IrBuilder *b, bool v) {
    IrInst *i = builder_new(b, IR_CONST, IR_T_I1);
    if (!i) return NULL;
    i->u.c.i = v ? 1 : 0;
    return i;
}

IrInst *ir_const_f64(IrBuilder *b, double v) {
    IrInst *i = builder_new(b, IR_CONST, IR_T_F64);
    if (!i) return NULL;
    if (v != v) {
        uint64_t nan_bits = 0x7ff8000000000000ull;
        memcpy(&v, &nan_bits, sizeof v);
    }
    i->u.c.f = v;
    return i;
}

IrInst *ir_const_null(IrBuilder *b) {
    IrInst *i = builder_new(b, IR_CONST, IR_T_PTR);
    if (!i) return NULL;
    i->u.c.is_null = true;
    return i;
}

IrInst *ir_bin(IrBuilder *b, IrOp op, IrVal a, IrVal c) {
    IrType t = ir_val_type(b->func, a);
    IrInst *i = builder_new(b, op, t);
    if (!i) return NULL;
    i->u.bin.a = a;
    i->u.bin.b = c;
    return i;
}

IrInst *ir_unary(IrBuilder *b, IrOp op, IrVal a) {
    IrType t = ir_val_type(b->func, a);
    IrInst *i = builder_new(b, op, t);
    if (!i) return NULL;
    i->u.bin.a = a;
    i->u.bin.b = IR_NOVAL;
    return i;
}

IrInst *ir_icmp(IrBuilder *b, IrPred pred, IrVal a, IrVal c) {
    IrInst *i = builder_new(b, IR_ICMP, IR_T_I1);
    if (!i) return NULL;
    i->u.cmp.pred = pred;
    i->u.cmp.a = a;
    i->u.cmp.b = c;
    return i;
}

IrInst *ir_fcmp(IrBuilder *b, IrPred pred, IrVal a, IrVal c) {
    IrInst *i = builder_new(b, IR_FCMP, IR_T_I1);
    if (!i) return NULL;
    i->u.cmp.pred = pred;
    i->u.cmp.a = a;
    i->u.cmp.b = c;
    return i;
}

IrInst *ir_conv(IrBuilder *b, IrOp op, IrVal v, IrType to) {
    IrInst *i = builder_new(b, op, to);
    if (!i) return NULL;
    i->u.conv.v = v;
    return i;
}

IrInst *ir_inttoptr(IrBuilder *b, IrVal v) {
    IrInst *i = builder_new(b, IR_INTOP, IR_T_PTR);
    if (!i) return NULL;
    i->u.conv.v = v;
    return i;
}

IrInst *ir_ptrtoint(IrBuilder *b, IrVal v) {
    IrInst *i = builder_new(b, IR_PTRTOI, IR_T_I64);
    if (!i) return NULL;
    i->u.conv.v = v;
    return i;
}

IrInst *ir_bitcast(IrBuilder *b, IrVal v, IrType to) {
    IrInst *i = builder_new(b, IR_BITCAST, to);
    if (!i) return NULL;
    i->u.conv.v = v;
    return i;
}

IrInst *ir_alloca(IrBuilder *b, uint32_t bytes, uint32_t align) {
    IrInst *i = builder_new(b, IR_ALLOCA, IR_T_PTR);
    if (!i) return NULL;
    i->u.alloca.bytes = bytes;
    i->u.alloca.align = align;
    return i;
}

IrInst *ir_load(IrBuilder *b, IrVal ptr, IrType t, uint32_t align) {
    IrInst *i = builder_new(b, IR_LOAD, t);
    if (!i) return NULL;
    i->u.load.ptr = ptr;
    i->u.load.align = align;
    return i;
}

IrInst *ir_store(IrBuilder *b, IrVal ptr, IrVal val, uint32_t align) {
    IrInst *i = builder_new(b, IR_STORE, IR_T_VOID);
    if (!i) return NULL;
    i->u.store.ptr = ptr;
    i->u.store.val = val;
    i->u.store.align = align;
    return i;
}

IrInst *ir_gep(IrBuilder *b, IrVal base, IrVal byte_offset) {
    IrInst *i = builder_new(b, IR_GEP, IR_T_PTR);
    if (!i) return NULL;
    i->u.gep.base = base;
    i->u.gep.off = byte_offset;
    return i;
}

IrInst *ir_gep_const(IrBuilder *b, IrVal base, int64_t byte_offset) {
    IrInst *off = ir_const_int(b, IR_T_I64, byte_offset);
    if (!off) return NULL;
    return ir_gep(b, base, off->id);
}

IrInst *ir_global_addr(IrBuilder *b, const char *name) {
    IrInst *i = builder_new(b, IR_GLOBAL, IR_T_PTR);
    if (!i) return NULL;
    i->u.global.name = ir_strdup(b->mod, name);
    return i;
}

IrInst *ir_memcpy(IrBuilder *b, IrVal dst, IrVal src, IrVal len, uint32_t align) {
    IrInst *i = builder_new(b, IR_MEMCPY, IR_T_VOID);
    if (!i) return NULL;
    i->u.memcpy.dst = dst;
    i->u.memcpy.src = src;
    i->u.memcpy.len = len;
    i->u.memcpy.align = align;
    return i;
}

IrInst *ir_memset(IrBuilder *b, IrVal dst, IrVal byte, IrVal len, uint32_t align) {
    IrInst *i = builder_new(b, IR_MEMSET, IR_T_VOID);
    if (!i) return NULL;
    i->u.memset.dst = dst;
    i->u.memset.val = byte;
    i->u.memset.len = len;
    i->u.memset.align = align;
    return i;
}

IrInst *ir_br(IrBuilder *b, IrBlock *dest) {
    IrInst *i = builder_new(b, IR_BR, IR_T_VOID);
    if (!i) return NULL;
    i->u.br.dest = dest;
    return i;
}

IrInst *ir_condbr(IrBuilder *b, IrVal cond, IrBlock *if_true, IrBlock *if_false) {
    IrInst *i = builder_new(b, IR_CONDBR, IR_T_VOID);
    if (!i) return NULL;
    i->u.condbr.cond = cond;
    i->u.condbr.t = if_true;
    i->u.condbr.f = if_false;
    return i;
}

IrInst *ir_switch(IrBuilder *b, IrVal val, IrBlock *def, const IrCase *cases,
                  uint32_t ncases) {
    IrInst *i = builder_new(b, IR_SWITCH, IR_T_VOID);
    if (!i) return NULL;
    i->u.sw.val = val;
    i->u.sw.def = def;
    i->u.sw.ncases = ncases;
    if (ncases) {
        i->u.sw.cases = (IrCase *)ir_alloc(b->mod, (size_t)ncases * sizeof(IrCase));
        memcpy(i->u.sw.cases, cases, (size_t)ncases * sizeof(IrCase));
    }
    return i;
}

IrInst *ir_ret(IrBuilder *b, IrVal v) {
    IrInst *i = builder_new(b, IR_RET, IR_T_VOID);
    if (!i) return NULL;
    i->u.ret.val = v;
    return i;
}

IrInst *ir_ret_void(IrBuilder *b) {
    IrInst *i = builder_new(b, IR_RET, IR_T_VOID);
    if (!i) return NULL;
    i->u.ret.val = IR_NOVAL;
    return i;
}

IrInst *ir_unreachable(IrBuilder *b) {
    return builder_new(b, IR_UNREACHABLE, IR_T_VOID);
}

IrInst *ir_phi(IrBuilder *b, IrType t) {
    if (!b || !b->func || !b->block) {
        if (b) b->failed = true;
        return NULL;
    }
    IrInst *i = (IrInst *)ir_alloc(b->mod, sizeof *i);
    i->op = IR_PHI;
    i->type = t;
    IrVal id = (IrVal)b->func->nvalues;
    IrValInfo info = {t, i, b->block};
    value_append(b->mod, b->func, info);
    i->id = id;
    IrBlock *blk = b->block;
    IrInst *after = NULL;
    for (IrInst *p = blk->first; p && p->op == IR_PHI; p = p->next) after = p;
    if (after)
        ir_inst_insert_after(blk, after, i);
    else if (b->before && b->before->block == blk)
        ir_inst_insert_before(blk, b->before, i);
    else if (blk->first)
        ir_inst_insert_before(blk, blk->first, i);
    else
        ir_inst_append(blk, i);
    return i;
}

void ir_phi_add(IrInst *phi, IrVal val, IrBlock *from) {
    if (!phi || phi->op != IR_PHI || !phi->block) return;
    IrModule *m = phi->block->func->mod;
    uint32_t n = phi->u.phi.narms;
    IrPhiArm *arms = (IrPhiArm *)ir_alloc(m, (size_t)(n + 1) * sizeof(IrPhiArm));
    if (n) memcpy(arms, phi->u.phi.arms, (size_t)n * sizeof(IrPhiArm));
    arms[n].val = val;
    arms[n].block = from;
    phi->u.phi.arms = arms;
    phi->u.phi.narms = n + 1;
}

IrInst *ir_call(IrBuilder *b, const char *name, IrSig *sig, const IrVal *args,
                uint32_t nargs, uint32_t flags) {
    IrInst *i = builder_new(b, IR_CALL, sig ? sig->ret : IR_T_VOID);
    if (!i) return NULL;
    i->u.call.callee = ir_strdup(b->mod, name);
    i->u.call.callee_val = IR_NOVAL;
    i->u.call.sig = sig;
    i->u.call.nargs = nargs;
    i->u.call.flags = flags;
    if (nargs) {
        i->u.call.args = (IrVal *)ir_alloc(b->mod, (size_t)nargs * sizeof(IrVal));
        memcpy(i->u.call.args, args, (size_t)nargs * sizeof(IrVal));
    }
    return i;
}

IrInst *ir_calli(IrBuilder *b, IrVal callee, IrSig *sig, const IrVal *args,
                 uint32_t nargs, uint32_t flags) {
    IrInst *i = builder_new(b, IR_CALLI, sig ? sig->ret : IR_T_VOID);
    if (!i) return NULL;
    i->u.call.callee = NULL;
    i->u.call.callee_val = callee;
    i->u.call.sig = sig;
    i->u.call.nargs = nargs;
    i->u.call.flags = flags;
    if (nargs) {
        i->u.call.args = (IrVal *)ir_alloc(b->mod, (size_t)nargs * sizeof(IrVal));
        memcpy(i->u.call.args, args, (size_t)nargs * sizeof(IrVal));
    }
    return i;
}

// ---- printer -------------------------------------------------------------

typedef struct Pbuf {
    char *d;
    size_t len, cap;
} Pbuf;

static void pb_grow(Pbuf *b, size_t need) {
    if (b->len + need + 1 <= b->cap) return;
    size_t cap = b->cap ? b->cap * 2 : 4096;
    while (cap < b->len + need + 1) cap *= 2;
    char *d = (char *)realloc(b->d, cap);
    if (!d) {
        fprintf(stderr, "tandem: out of memory\n");
        exit(1);
    }
    b->d = d;
    b->cap = cap;
}

static void pb_add(Pbuf *b, const char *s, size_t n) {
    pb_grow(b, n);
    memcpy(b->d + b->len, s, n);
    b->len += n;
    b->d[b->len] = 0;
}

static void pb_str(Pbuf *b, const char *s) { pb_add(b, s, strlen(s)); }

static void pb_printf(Pbuf *b, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list copy;
    va_copy(copy, ap);
    int n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (n > 0) {
        pb_grow(b, (size_t)n);
        vsnprintf(b->d + b->len, (size_t)n + 1, fmt, ap);
        b->len += (size_t)n;
    }
    va_end(ap);
}

static void print_val(Pbuf *b, IrVal v) { pb_printf(b, "%%%u", v); }

static void print_sig_types(Pbuf *b, const IrSig *sig) {
    pb_str(b, "(");
    for (uint32_t i = 0; sig && i < sig->nparams; i++) {
        if (i) pb_str(b, ", ");
        pb_str(b, ir_type_name(sig->params[i]));
    }
    if (sig && sig->variadic) {
        if (sig->nparams) pb_str(b, ", ");
        pb_str(b, "...");
    }
    pb_str(b, ")");
}

static int64_t signed_const(IrType t, int64_t raw) {
    int bits = ir_type_bits(t);
    if (bits <= 1) return raw & 1;
    if (bits >= 64) return raw;
    uint64_t mask = (1ull << bits) - 1;
    uint64_t u = (uint64_t)raw & mask;
    if (u & (1ull << (bits - 1))) u |= ~mask;
    int64_t out;
    memcpy(&out, &u, sizeof out);
    return out;
}

static void format_const(Pbuf *b, const IrInst *i) {
    IrType t = i->type;
    pb_printf(b, "const %s ", ir_type_name(t));
    if (t == IR_T_F64) {
        double v = i->u.c.f;
        if (isnan(v))
            pb_str(b, "nan");
        else if (isinf(v))
            pb_str(b, v < 0 ? "-inf" : "inf");
        else
            pb_printf(b, "%a", v);
    } else if (t == IR_T_PTR) {
        pb_str(b, "null");
    } else {
        pb_printf(b, "%lld", (long long)signed_const(t, i->u.c.i));
    }
}

static void format_call(Pbuf *b, const IrInst *i) {
    if (i->type != IR_T_VOID) pb_printf(b, "%%%u = ", i->id);
    pb_str(b, i->op == IR_CALL ? "call" : "calli");
    if (i->u.call.flags & IR_CALL_PURE) pb_str(b, " pure");
    if (i->u.call.flags & IR_CALL_SAFEPOINT) pb_str(b, " safepoint");
    if (i->u.call.flags & IR_CALL_TAIL) pb_str(b, " tail");
    if (i->op == IR_CALL) {
        pb_printf(b, " @%s", i->u.call.callee);
    } else {
        pb_str(b, " ");
        print_val(b, i->u.call.callee_val);
    }
    const IrSig *sig = i->u.call.sig;
    uint32_t nfixed = sig ? sig->nparams : i->u.call.nargs;
    bool variadic = sig && sig->variadic;
    pb_str(b, "(");
    for (uint32_t k = 0; k < i->u.call.nargs; k++) {
        if (variadic && k == nfixed)
            pb_str(b, k ? " | " : "| ");
        else if (k)
            pb_str(b, ", ");
        IrType at = (k < nfixed && sig)
                        ? sig->params[k]
                        : ir_val_type(i->block->func, i->u.call.args[k]);
        pb_printf(b, "%s ", ir_type_name(at));
        print_val(b, i->u.call.args[k]);
    }
    if (variadic && nfixed == i->u.call.nargs) {
        pb_str(b, i->u.call.nargs ? " |" : "|");
    }
    pb_str(b, ")");
    if (sig) pb_printf(b, " -> %s", ir_type_name(sig->ret));
}

static void format_inst(Pbuf *b, const IrInst *i) {
    switch (i->op) {
        case IR_CONST:
            if (i->id != IR_NOVAL) pb_printf(b, "%%%u = ", i->id);
            format_const(b, i);
            break;
        case IR_NEG: case IR_FNEG:
            pb_printf(b, "%%%u = %s %s ", i->id, ir_op_name(i->op),
                      ir_type_name(i->type));
            print_val(b, i->u.bin.a);
            break;
        case IR_ADD: case IR_SUB: case IR_MUL: case IR_SDIV: case IR_UDIV:
        case IR_SREM: case IR_UREM: case IR_AND: case IR_OR: case IR_XOR:
        case IR_SHL: case IR_LSHR: case IR_ASHR: case IR_FADD: case IR_FSUB:
        case IR_FMUL: case IR_FDIV: case IR_FREM:
            pb_printf(b, "%%%u = %s %s ", i->id, ir_op_name(i->op),
                      ir_type_name(i->type));
            print_val(b, i->u.bin.a);
            pb_str(b, ", ");
            print_val(b, i->u.bin.b);
            break;
        case IR_ICMP:
            pb_printf(b, "%%%u = icmp %s ", i->id, ir_pred_name(i->u.cmp.pred));
            print_val(b, i->u.cmp.a);
            pb_str(b, ", ");
            print_val(b, i->u.cmp.b);
            break;
        case IR_FCMP:
            pb_printf(b, "%%%u = fcmp %s ", i->id, ir_pred_name(i->u.cmp.pred));
            print_val(b, i->u.cmp.a);
            pb_str(b, ", ");
            print_val(b, i->u.cmp.b);
            break;
        case IR_TRUNC: case IR_ZEXT: case IR_SEXT: case IR_SITOFP:
        case IR_UITOFP: case IR_FPTOSI: case IR_FPTOUI:
            pb_printf(b, "%%%u = %s ", i->id, ir_op_name(i->op));
            print_val(b, i->u.conv.v);
            pb_printf(b, " to %s", ir_type_name(i->type));
            break;
        case IR_BITCAST:
            pb_printf(b, "%%%u = bitcast ", i->id);
            print_val(b, i->u.conv.v);
            pb_printf(b, " to %s", ir_type_name(i->type));
            break;
        case IR_INTOP: case IR_PTRTOI:
            pb_printf(b, "%%%u = %s ", i->id, ir_op_name(i->op));
            print_val(b, i->u.conv.v);
            break;
        case IR_ALLOCA:
            pb_printf(b, "%%%u = alloca %u align %u", i->id, i->u.alloca.bytes,
                      i->u.alloca.align);
            break;
        case IR_LOAD:
            pb_printf(b, "%%%u = load %s ", i->id, ir_type_name(i->type));
            print_val(b, i->u.load.ptr);
            pb_printf(b, " align %u", i->u.load.align);
            break;
        case IR_STORE:
            pb_str(b, "store ");
            print_val(b, i->u.store.val);
            pb_str(b, ", ");
            print_val(b, i->u.store.ptr);
            pb_printf(b, " align %u", i->u.store.align);
            break;
        case IR_GEP:
            pb_printf(b, "%%%u = gep ", i->id);
            print_val(b, i->u.gep.base);
            pb_str(b, ", ");
            print_val(b, i->u.gep.off);
            break;
        case IR_GLOBAL:
            pb_printf(b, "%%%u = global @%s", i->id, i->u.global.name);
            break;
        case IR_MEMCPY:
            pb_str(b, "memcpy ");
            print_val(b, i->u.memcpy.dst);
            pb_str(b, ", ");
            print_val(b, i->u.memcpy.src);
            pb_str(b, ", ");
            print_val(b, i->u.memcpy.len);
            pb_printf(b, " align %u", i->u.memcpy.align);
            break;
        case IR_MEMSET:
            pb_str(b, "memset ");
            print_val(b, i->u.memset.dst);
            pb_str(b, ", ");
            print_val(b, i->u.memset.val);
            pb_str(b, ", ");
            print_val(b, i->u.memset.len);
            pb_printf(b, " align %u", i->u.memset.align);
            break;
        case IR_BR:
            pb_printf(b, "br %s", i->u.br.dest ? i->u.br.dest->label : "?");
            break;
        case IR_CONDBR:
            pb_str(b, "condbr ");
            print_val(b, i->u.condbr.cond);
            pb_printf(b, ", %s, %s", i->u.condbr.t ? i->u.condbr.t->label : "?",
                      i->u.condbr.f ? i->u.condbr.f->label : "?");
            break;
        case IR_SWITCH:
            pb_str(b, "switch ");
            print_val(b, i->u.sw.val);
            pb_printf(b, ", %s [", i->u.sw.def ? i->u.sw.def->label : "?");
            for (uint32_t k = 0; k < i->u.sw.ncases; k++) {
                pb_str(b, k ? ", " : " ");
                pb_printf(b, "%lld -> %s", (long long)i->u.sw.cases[k].key,
                          i->u.sw.cases[k].dest ? i->u.sw.cases[k].dest->label : "?");
            }
            pb_str(b, " ]");
            break;
        case IR_RET:
            if (i->u.ret.val == IR_NOVAL) {
                pb_str(b, "ret void");
            } else {
                IrType rt = i->block ? ir_val_type(i->block->func, i->u.ret.val)
                                     : IR_T_VOID;
                pb_printf(b, "ret %s ", ir_type_name(rt));
                print_val(b, i->u.ret.val);
            }
            break;
        case IR_UNREACHABLE:
            pb_str(b, "unreachable");
            break;
        case IR_PHI:
            pb_printf(b, "%%%u = phi %s", i->id, ir_type_name(i->type));
            for (uint32_t k = 0; k < i->u.phi.narms; k++) {
                pb_str(b, k ? ", [" : " [");
                print_val(b, i->u.phi.arms[k].val);
                pb_printf(b, ", %s]",
                          i->u.phi.arms[k].block ? i->u.phi.arms[k].block->label : "?");
            }
            break;
        case IR_CALL: case IR_CALLI:
            format_call(b, i);
            break;
        default:
            pb_str(b, "?");
            break;
    }
}

void ir_print_inst(FILE *out, const IrInst *i) {
    Pbuf b = {0};
    format_inst(&b, i);
    if (b.d) {
        fputs(b.d, out);
        free(b.d);
    }
}

static void print_global(Pbuf *b, const IrGlobal *g, const char *ind) {
    pb_str(b, ind);
    if (g->is_extern) pb_str(b, "extern ");
    if (g->is_const) pb_str(b, "const ");
    if (g->is_internal) pb_str(b, "internal ");
    pb_printf(b, "global @%s align %u size %llu", g->name, g->align,
              (unsigned long long)g->size);
    if (g->ptr_init) pb_printf(b, " ptr @%s", g->ptr_init);
    if (g->init && g->init_len) {
        pb_str(b, " data");
        for (uint32_t i = 0; i < g->init_len; i++) pb_printf(b, " %u", g->init[i]);
    }
    pb_str(b, "\n");
}

static void print_func_text(Pbuf *b, const IrFunc *f, const char *ind) {
    if (f->is_decl) {
        pb_str(b, ind);
        pb_str(b, "declare ");
        if (f->is_internal) pb_str(b, "internal ");
        pb_printf(b, "@%s", f->name);
        print_sig_types(b, f->sig);
        pb_printf(b, " -> %s\n", ir_type_name(f->sig ? f->sig->ret : IR_T_VOID));
        return;
    }
    pb_str(b, ind);
    pb_str(b, "func ");
    if (f->is_internal) pb_str(b, "internal ");
    pb_printf(b, "@%s", f->name);
    print_sig_types(b, f->sig);
    pb_printf(b, " -> %s {\n", ir_type_name(f->sig ? f->sig->ret : IR_T_VOID));
    for (uint32_t bi = 0; bi < f->nblocks; bi++) {
        IrBlock *blk = f->blocks[bi];
        pb_printf(b, "%s%s:\n", ind, blk->label);
        for (IrInst *i = blk->first; i; i = i->next) {
            pb_str(b, ind);
            pb_str(b, "  ");
            format_inst(b, i);
            pb_str(b, "\n");
        }
    }
    pb_printf(b, "%s}\n", ind);
}

void ir_print_func(FILE *out, const IrFunc *f) {
    Pbuf b = {0};
    print_func_text(&b, f, "");
    if (b.d) {
        fputs(b.d, out);
        free(b.d);
    }
}

void ir_print_module(FILE *out, const IrModule *m) {
    Pbuf b = {0};
    pb_str(&b, "module {\n");
    for (const IrGlobal *g = m->globals; g; g = g->next) print_global(&b, g, "  ");
    for (const IrFunc *f = m->funcs; f; f = f->next) print_func_text(&b, f, "  ");
    pb_str(&b, "}\n");
    if (b.d) {
        fputs(b.d, out);
        free(b.d);
    }
}

char *ir_module_text(const IrModule *m) {
    Pbuf b = {0};
    pb_str(&b, "module {\n");
    for (const IrGlobal *g = m->globals; g; g = g->next) print_global(&b, g, "  ");
    for (const IrFunc *f = m->funcs; f; f = f->next) print_func_text(&b, f, "  ");
    pb_str(&b, "}\n");
    return b.d;
}

// ---- parser --------------------------------------------------------------

typedef struct Lexer {
    const char *p;
    int line, col;
} Lexer;

typedef enum {
    T_EOF = 0,
    T_IDENT,
    T_VAL,
    T_SYM,
    T_INT,
    T_FLOAT,
    T_PUNCT,
    T_ARROW,
    T_DOTS,
} TokKind;

typedef struct Tok {
    TokKind kind;
    char text[128];
    int line, col;
    int64_t ival;
    double fval;
    IrVal vval;
} Tok;

typedef struct PendingBlock {
    const char *name;
    IrBlock *block;
    struct PendingBlock *next;
} PendingBlock;

typedef struct Parser {
    IrModule *mod;
    Lexer lx;
    Tok cur;
    IrFunc *func;
    IrBlock *block;
    PendingBlock *pending;
    IrParseError *err;
    bool failed;
} Parser;

static void perr(Parser *ps, const char *fmt, ...) {
    if (ps->failed) return;
    ps->failed = true;
    if (ps->err) {
        ps->err->line = ps->cur.line;
        ps->err->col = ps->cur.col;
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(ps->err->msg, sizeof ps->err->msg, fmt, ap);
        va_end(ap);
    }
}

static void lex_next(Lexer *lx, Tok *t) {
    memset(t, 0, sizeof *t);
    const char *p = lx->p;
    while (*p) {
        if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            if (*p == '\n') {
                lx->line++;
                lx->col = 1;
            } else {
                lx->col++;
            }
            p++;
        } else if (*p == ';') {
            while (*p && *p != '\n') {
                p++;
                lx->col++;
            }
        } else {
            break;
        }
    }
    t->line = lx->line;
    t->col = lx->col;
    if (!*p) {
        t->kind = T_EOF;
        lx->p = p;
        return;
    }
    const char *start = p;
    size_t n = 0;
    size_t maxn = sizeof(t->text) - 1;
#define PUT(c) do { if (n < maxn) t->text[n++] = (char)(c); } while (0)

    if (*p == '@') {
        p++;
        PUT('@');
        while (isalnum((unsigned char)*p) || *p == '_' || *p == '.' || *p == '$') {
            PUT(*p);
            p++;
        }
        t->kind = T_SYM;
        t->text[n] = 0;
    } else if (*p == '%') {
        p++;
        uint64_t v = 0;
        bool any = false;
        while (isdigit((unsigned char)*p)) {
            v = v * 10 + (uint64_t)(*p - '0');
            if (v > 0xfffffff0u) v = 0xfffffff0u;
            any = true;
            p++;
        }
        if (!any) {
            t->kind = T_PUNCT;
            t->text[0] = '%';
            t->text[1] = 0;
        } else {
            t->kind = T_VAL;
            t->vval = (IrVal)v;
            snprintf(t->text, sizeof t->text, "%%%llu", (unsigned long long)v);
        }
    } else if (isdigit((unsigned char)*p) ||
               (*p == '-' &&
                (isdigit((unsigned char)p[1]) || p[1] == '.' || p[1] == 'i' ||
                 p[1] == 'n'))) {
        if (*p == '-') {
            PUT(*p);
            p++;
        }
        if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) {
            PUT(*p++);
            PUT(*p++);
            while (isxdigit((unsigned char)*p)) {
                PUT(*p);
                p++;
            }
            if (*p == '.') {
                PUT(*p++);
                while (isxdigit((unsigned char)*p)) {
                    PUT(*p);
                    p++;
                }
            }
            if (*p == 'p' || *p == 'P') {
                PUT(*p++);
                if (*p == '+' || *p == '-') PUT(*p++);
                while (isdigit((unsigned char)*p)) {
                    PUT(*p);
                    p++;
                }
            }
            t->kind = T_FLOAT;
        } else if (p[0] == 'i' || p[0] == 'n') {
            while (isalpha((unsigned char)*p)) {
                PUT(*p);
                p++;
            }
            t->kind = T_FLOAT;
        } else {
            while (isdigit((unsigned char)*p)) {
                PUT(*p);
                p++;
            }
            bool is_float = false;
            if (*p == '.') {
                is_float = true;
                PUT(*p++);
                while (isdigit((unsigned char)*p)) {
                    PUT(*p);
                    p++;
                }
            }
            if (*p == 'e' || *p == 'E') {
                is_float = true;
                PUT(*p++);
                if (*p == '+' || *p == '-') PUT(*p++);
                while (isdigit((unsigned char)*p)) {
                    PUT(*p);
                    p++;
                }
            }
            t->kind = is_float ? T_FLOAT : T_INT;
        }
        t->text[n] = 0;
        if (t->kind == T_INT)
            t->ival = strtoll(t->text, NULL, 0);
        else
            t->fval = strtod(t->text, NULL);
    } else if (isalpha((unsigned char)*p) || *p == '_') {
        while (isalnum((unsigned char)*p) || *p == '_' || *p == '.') {
            PUT(*p);
            p++;
        }
        t->kind = T_IDENT;
        t->text[n] = 0;
    } else if (*p == '-' && p[1] == '>') {
        p += 2;
        t->kind = T_ARROW;
        strcpy(t->text, "->");
    } else if (p[0] == '.' && p[1] == '.' && p[2] == '.') {
        p += 3;
        t->kind = T_DOTS;
        strcpy(t->text, "...");
    } else if (strchr("{}()[],:=|", *p)) {
        p++;
        t->kind = T_PUNCT;
        t->text[0] = start[0];
        t->text[1] = 0;
    } else {
        p++;
        t->kind = T_PUNCT;
        t->text[0] = start[0];
        t->text[1] = 0;
    }
#undef PUT
    lx->col += (int)(p - start);
    lx->p = p;
}

static void advance(Parser *ps) { lex_next(&ps->lx, &ps->cur); }

static Tok peek_at(Parser *ps, int n) {
    Lexer copy = ps->lx;
    Tok t;
    lex_next(&copy, &t);
    for (int i = 1; i < n; i++) lex_next(&copy, &t);
    return t;
}

static bool is_punct(Parser *ps, char c) {
    return ps->cur.kind == T_PUNCT && ps->cur.text[0] == c;
}

static bool is_ident(Parser *ps, const char *s) {
    return ps->cur.kind == T_IDENT && strcmp(ps->cur.text, s) == 0;
}

static bool expect_punct(Parser *ps, char c) {
    if (!is_punct(ps, c)) {
        perr(ps, "expected '%c'", c);
        return false;
    }
    advance(ps);
    return true;
}

static bool expect_ident(Parser *ps, const char *s) {
    if (!is_ident(ps, s)) {
        perr(ps, "expected '%s'", s);
        return false;
    }
    advance(ps);
    return true;
}

static bool parse_type(Parser *ps, IrType *out) {
    if (ps->cur.kind != T_IDENT) {
        perr(ps, "expected a type");
        return false;
    }
    int t = ir_type_from_name(ps->cur.text);
    if (t < 0) {
        perr(ps, "unknown type '%s'", ps->cur.text);
        return false;
    }
    *out = (IrType)t;
    advance(ps);
    return true;
}

static bool parse_val(Parser *ps, IrVal *out) {
    if (ps->cur.kind != T_VAL) {
        perr(ps, "expected a value (%%N)");
        return false;
    }
    *out = ps->cur.vval;
    advance(ps);
    return true;
}

static bool parse_u32(Parser *ps, uint32_t *out) {
    if (ps->cur.kind != T_INT || ps->cur.ival < 0 || ps->cur.ival > UINT32_MAX) {
        perr(ps, "expected a non-negative integer");
        return false;
    }
    *out = (uint32_t)ps->cur.ival;
    advance(ps);
    return true;
}

static bool parse_symbol(Parser *ps, char *dst, size_t cap) {
    if (ps->cur.kind != T_SYM || ps->cur.text[0] != '@') {
        perr(ps, "expected a @symbol");
        return false;
    }
    snprintf(dst, cap, "%s", ps->cur.text + 1);
    advance(ps);
    return true;
}

static void ensure_value(Parser *ps, IrVal v) {
    IrFunc *f = ps->func;
    if (!f || v == IR_NOVAL) return;
    if (v < f->nvalues) return;
    uint32_t old_cap = f->cap_values;
    uint32_t need = v + 1;
    uint32_t cap = old_cap ? old_cap : 8;
    while (cap < need) cap *= 2;
    f->values = (IrValInfo *)ir_realloc(ps->mod, f->values,
                                        (size_t)old_cap * sizeof(IrValInfo),
                                        (size_t)cap * sizeof(IrValInfo));
    for (uint32_t i = old_cap; i < cap; i++) {
        f->values[i].type = IR_T_VOID;
        f->values[i].def = NULL;
        f->values[i].block = NULL;
    }
    f->cap_values = cap;
    if (f->nvalues < need) f->nvalues = need;
}

static bool define_value(Parser *ps, IrInst *i, IrVal v, IrType t) {
    IrFunc *f = ps->func;
    if (v < f->nparams ||
        (v < f->nvalues && f->values[v].def != NULL)) {
        perr(ps, "value %%%u is defined twice", v);
        return false;
    }
    ensure_value(ps, v);
    f->values[v].type = t;
    f->values[v].def = i;
    f->values[v].block = ps->block;
    i->id = v;
    i->type = t;
    return true;
}

static IrBlock *pending_block(Parser *ps, const char *name) {
    for (PendingBlock *p = ps->pending; p; p = p->next)
        if (strcmp(p->name, name) == 0) return p->block;
    IrBlock *b = (IrBlock *)ir_alloc(ps->mod, sizeof *b);
    b->label = ir_strdup(ps->mod, name);
    b->id = -1;
    b->func = ps->func;
    PendingBlock *p = (PendingBlock *)ir_alloc(ps->mod, sizeof *p);
    p->name = b->label;
    p->block = b;
    p->next = ps->pending;
    ps->pending = p;
    return b;
}

static IrBlock *block_ref(Parser *ps, const char *name) {
    for (uint32_t i = 0; i < ps->func->nblocks; i++)
        if (strcmp(ps->func->blocks[i]->label, name) == 0) return ps->func->blocks[i];
    return pending_block(ps, name);
}

static bool parse_case_label(Parser *ps, IrBlock **out) {
    if (ps->cur.kind != T_IDENT) {
        perr(ps, "expected a block label");
        return false;
    }
    *out = block_ref(ps, ps->cur.text);
    advance(ps);
    return true;
}

static IrInst *inst_alloc_parsed(IrModule *m, IrOp op) {
    IrInst *i = (IrInst *)ir_alloc(m, sizeof *i);
    i->op = op;
    i->type = IR_T_VOID;
    i->id = IR_NOVAL;
    return i;
}

static bool parse_instruction(Parser *ps) {
    bool has_result = false;
    IrVal rid = 0;
    if (ps->cur.kind == T_VAL) {
        has_result = true;
        rid = ps->cur.vval;
        advance(ps);
        if (!expect_punct(ps, '=')) return false;
    }
    if (ps->cur.kind != T_IDENT) {
        perr(ps, "expected an instruction");
        return false;
    }
    int opi = ir_op_from_name(ps->cur.text);
    if (opi < 0) {
        perr(ps, "unknown instruction '%s'", ps->cur.text);
        return false;
    }
    IrOp op = (IrOp)opi;
    advance(ps);
    IrInst *inst = inst_alloc_parsed(ps->mod, op);
    IrType rtype = IR_T_VOID;
    bool expects_result = true;

    switch (op) {
        case IR_CONST: {
            IrType t;
            if (!parse_type(ps, &t)) return false;
            rtype = t;
            if (t == IR_T_F64) {
                if (ps->cur.kind == T_FLOAT) {
                    inst->u.c.f = ps->cur.fval;
                } else if (ps->cur.kind == T_INT) {
                    inst->u.c.f = (double)ps->cur.ival;
                } else if (ps->cur.kind == T_IDENT &&
                           (strcmp(ps->cur.text, "inf") == 0 ||
                            strcmp(ps->cur.text, "nan") == 0 ||
                            strcmp(ps->cur.text, "-inf") == 0 ||
                            strcmp(ps->cur.text, "-nan") == 0)) {
                    inst->u.c.f = strtod(ps->cur.text, NULL);
                } else {
                    perr(ps, "expected a float literal");
                    return false;
                }
                advance(ps);
            } else if (t == IR_T_PTR) {
                if (!expect_ident(ps, "null")) return false;
                inst->u.c.is_null = true;
            } else if (ir_type_is_int(t)) {
                if (ps->cur.kind != T_INT) {
                    perr(ps, "expected an integer literal");
                    return false;
                }
                inst->u.c.i = masked_int(t, ps->cur.ival);
                advance(ps);
            } else {
                perr(ps, "cannot declare a constant of type %s", ir_type_name(t));
                return false;
            }
            break;
        }
        case IR_ADD: case IR_SUB: case IR_MUL: case IR_SDIV: case IR_UDIV:
        case IR_SREM: case IR_UREM: case IR_AND: case IR_OR: case IR_XOR:
        case IR_SHL: case IR_LSHR: case IR_ASHR: case IR_FADD: case IR_FSUB:
        case IR_FMUL: case IR_FDIV: case IR_FREM: {
            if (!parse_type(ps, &rtype)) return false;
            if (!parse_val(ps, &inst->u.bin.a)) return false;
            if (!expect_punct(ps, ',')) return false;
            if (!parse_val(ps, &inst->u.bin.b)) return false;
            break;
        }
        case IR_NEG: case IR_FNEG: {
            if (!parse_type(ps, &rtype)) return false;
            if (!parse_val(ps, &inst->u.bin.a)) return false;
            inst->u.bin.b = IR_NOVAL;
            break;
        }
        case IR_ICMP: {
            rtype = IR_T_I1;
            int pred = -1;
            if (ps->cur.kind == T_IDENT)
                pred = ir_icmp_pred_from_name(ps->cur.text);
            if (pred < 0) {
                perr(ps, "unknown icmp predicate");
                return false;
            }
            inst->u.cmp.pred = (IrPred)pred;
            advance(ps);
            if (!parse_val(ps, &inst->u.cmp.a)) return false;
            if (!expect_punct(ps, ',')) return false;
            if (!parse_val(ps, &inst->u.cmp.b)) return false;
            break;
        }
        case IR_FCMP: {
            rtype = IR_T_I1;
            int pred = -1;
            if (ps->cur.kind == T_IDENT)
                pred = ir_fcmp_pred_from_name(ps->cur.text);
            if (pred < 0) {
                perr(ps, "unknown fcmp predicate");
                return false;
            }
            inst->u.cmp.pred = (IrPred)pred;
            advance(ps);
            if (!parse_val(ps, &inst->u.cmp.a)) return false;
            if (!expect_punct(ps, ',')) return false;
            if (!parse_val(ps, &inst->u.cmp.b)) return false;
            break;
        }
        case IR_TRUNC: case IR_ZEXT: case IR_SEXT: case IR_SITOFP:
        case IR_UITOFP: case IR_FPTOSI: case IR_FPTOUI: case IR_BITCAST: {
            if (!parse_val(ps, &inst->u.conv.v)) return false;
            if (!expect_ident(ps, "to")) return false;
            if (!parse_type(ps, &rtype)) return false;
            break;
        }
        case IR_INTOP: {
            rtype = IR_T_PTR;
            if (!parse_val(ps, &inst->u.conv.v)) return false;
            break;
        }
        case IR_PTRTOI: {
            rtype = IR_T_I64;
            if (!parse_val(ps, &inst->u.conv.v)) return false;
            break;
        }
        case IR_ALLOCA: {
            rtype = IR_T_PTR;
            if (!parse_u32(ps, &inst->u.alloca.bytes)) return false;
            if (!expect_ident(ps, "align")) return false;
            if (!parse_u32(ps, &inst->u.alloca.align)) return false;
            break;
        }
        case IR_LOAD: {
            if (!parse_type(ps, &rtype)) return false;
            if (!parse_val(ps, &inst->u.load.ptr)) return false;
            if (!expect_ident(ps, "align")) return false;
            if (!parse_u32(ps, &inst->u.load.align)) return false;
            break;
        }
        case IR_STORE: {
            expects_result = false;
            if (!parse_val(ps, &inst->u.store.val)) return false;
            if (!expect_punct(ps, ',')) return false;
            if (!parse_val(ps, &inst->u.store.ptr)) return false;
            if (!expect_ident(ps, "align")) return false;
            if (!parse_u32(ps, &inst->u.store.align)) return false;
            break;
        }
        case IR_GEP: {
            rtype = IR_T_PTR;
            if (!parse_val(ps, &inst->u.gep.base)) return false;
            if (!expect_punct(ps, ',')) return false;
            if (!parse_val(ps, &inst->u.gep.off)) return false;
            break;
        }
        case IR_GLOBAL: {
            rtype = IR_T_PTR;
            char name[128];
            if (!parse_symbol(ps, name, sizeof name)) return false;
            inst->u.global.name = ir_strdup(ps->mod, name);
            break;
        }
        case IR_MEMCPY: {
            expects_result = false;
            if (!parse_val(ps, &inst->u.memcpy.dst)) return false;
            if (!expect_punct(ps, ',')) return false;
            if (!parse_val(ps, &inst->u.memcpy.src)) return false;
            if (!expect_punct(ps, ',')) return false;
            if (!parse_val(ps, &inst->u.memcpy.len)) return false;
            if (!expect_ident(ps, "align")) return false;
            if (!parse_u32(ps, &inst->u.memcpy.align)) return false;
            break;
        }
        case IR_MEMSET: {
            expects_result = false;
            if (!parse_val(ps, &inst->u.memset.dst)) return false;
            if (!expect_punct(ps, ',')) return false;
            if (!parse_val(ps, &inst->u.memset.val)) return false;
            if (!expect_punct(ps, ',')) return false;
            if (!parse_val(ps, &inst->u.memset.len)) return false;
            if (!expect_ident(ps, "align")) return false;
            if (!parse_u32(ps, &inst->u.memset.align)) return false;
            break;
        }
        case IR_BR: {
            expects_result = false;
            if (!parse_case_label(ps, &inst->u.br.dest)) return false;
            break;
        }
        case IR_CONDBR: {
            expects_result = false;
            if (!parse_val(ps, &inst->u.condbr.cond)) return false;
            if (!expect_punct(ps, ',')) return false;
            if (!parse_case_label(ps, &inst->u.condbr.t)) return false;
            if (!expect_punct(ps, ',')) return false;
            if (!parse_case_label(ps, &inst->u.condbr.f)) return false;
            break;
        }
        case IR_SWITCH: {
            expects_result = false;
            if (!parse_val(ps, &inst->u.sw.val)) return false;
            if (!expect_punct(ps, ',')) return false;
            if (!parse_case_label(ps, &inst->u.sw.def)) return false;
            if (!expect_punct(ps, '[')) return false;
            uint32_t cap = 0, n = 0;
            IrCase *cases = NULL;
            while (!is_punct(ps, ']')) {
                if (ps->cur.kind != T_INT) {
                    perr(ps, "expected a switch case key");
                    return false;
                }
                int64_t key = ps->cur.ival;
                advance(ps);
                if (ps->cur.kind != T_ARROW) {
                    perr(ps, "expected '->'");
                    return false;
                }
                advance(ps);
                IrBlock *dest;
                if (!parse_case_label(ps, &dest)) return false;
                if (n == cap) {
                    uint32_t ncap = cap ? cap * 2 : 4;
                    IrCase *nc =
                        (IrCase *)ir_alloc(ps->mod, (size_t)ncap * sizeof(IrCase));
                    if (n) memcpy(nc, cases, (size_t)n * sizeof(IrCase));
                    cases = nc;
                    cap = ncap;
                }
                cases[n].key = key;
                cases[n].dest = dest;
                n++;
                if (is_punct(ps, ',')) {
                    advance(ps);
                } else if (!is_punct(ps, ']')) {
                    perr(ps, "expected ',' or ']' in switch");
                    return false;
                }
            }
            advance(ps);
            inst->u.sw.cases = cases;
            inst->u.sw.ncases = n;
            break;
        }
        case IR_RET: {
            expects_result = false;
            if (is_ident(ps, "void")) {
                inst->u.ret.val = IR_NOVAL;
                advance(ps);
            } else {
                IrType rt;
                if (!parse_type(ps, &rt)) return false;
                if (!parse_val(ps, &inst->u.ret.val)) return false;
            }
            break;
        }
        case IR_UNREACHABLE:
            expects_result = false;
            break;
        case IR_PHI: {
            if (!parse_type(ps, &rtype)) return false;
            uint32_t cap = 0, n = 0;
            IrPhiArm *arms = NULL;
            if (is_punct(ps, '[')) {
                for (;;) {
                    if (!expect_punct(ps, '[')) return false;
                    IrVal v;
                    if (!parse_val(ps, &v)) return false;
                    if (!expect_punct(ps, ',')) return false;
                    IrBlock *from;
                    if (!parse_case_label(ps, &from)) return false;
                    if (!expect_punct(ps, ']')) return false;
                    if (n == cap) {
                        uint32_t ncap = cap ? cap * 2 : 4;
                        IrPhiArm *na = (IrPhiArm *)ir_alloc(
                            ps->mod, (size_t)ncap * sizeof(IrPhiArm));
                        if (n) memcpy(na, arms, (size_t)n * sizeof(IrPhiArm));
                        arms = na;
                        cap = ncap;
                    }
                    arms[n].val = v;
                    arms[n].block = from;
                    n++;
                    if (is_punct(ps, ',')) {
                        advance(ps);
                        continue;
                    }
                    break;
                }
            }
            inst->u.phi.arms = arms;
            inst->u.phi.narms = n;
            break;
        }
        case IR_CALL: case IR_CALLI: {
            uint32_t flags = 0;
            while (ps->cur.kind == T_IDENT) {
                if (strcmp(ps->cur.text, "pure") == 0) {
                    flags |= IR_CALL_PURE;
                    advance(ps);
                } else if (strcmp(ps->cur.text, "safepoint") == 0) {
                    flags |= IR_CALL_SAFEPOINT;
                    advance(ps);
                } else if (strcmp(ps->cur.text, "tail") == 0) {
                    flags |= IR_CALL_TAIL;
                    advance(ps);
                } else {
                    break;
                }
            }
            inst->u.call.flags = flags;
            if (op == IR_CALL) {
                char name[128];
                if (!parse_symbol(ps, name, sizeof name)) return false;
                inst->u.call.callee = ir_strdup(ps->mod, name);
                inst->u.call.callee_val = IR_NOVAL;
            } else {
                if (!parse_val(ps, &inst->u.call.callee_val)) return false;
            }
            if (!expect_punct(ps, '(')) return false;
            uint32_t cap = 0, n = 0;
            IrVal *args = NULL;
            IrType *types = NULL;
            bool variadic = false;
            uint32_t nfixed = 0;
            if (!is_punct(ps, ')')) {
                for (;;) {
                    if (is_punct(ps, '|')) {
                        variadic = true;
                        nfixed = n;
                        advance(ps);
                        if (is_punct(ps, ')')) break;
                    }
                    IrType at;
                    IrVal av;
                    if (!parse_type(ps, &at)) return false;
                    if (!parse_val(ps, &av)) return false;
                    if (n == cap) {
                        uint32_t ncap = cap ? cap * 2 : 4;
                        IrVal *na =
                            (IrVal *)ir_alloc(ps->mod, (size_t)ncap * sizeof(IrVal));
                        IrType *nt =
                            (IrType *)ir_alloc(ps->mod, (size_t)ncap * sizeof(IrType));
                        if (n) {
                            memcpy(na, args, (size_t)n * sizeof(IrVal));
                            memcpy(nt, types, (size_t)n * sizeof(IrType));
                        }
                        args = na;
                        types = nt;
                        cap = ncap;
                    }
                    args[n] = av;
                    types[n] = at;
                    n++;
                    if (is_punct(ps, ',') || is_punct(ps, '|')) {
                        if (is_punct(ps, ',')) advance(ps);
                        continue;
                    }
                    break;
                }
            }
            if (!expect_punct(ps, ')')) return false;
            if (ps->cur.kind != T_ARROW) {
                perr(ps, "expected '->'");
                return false;
            }
            advance(ps);
            IrType ret;
            if (!parse_type(ps, &ret)) return false;
            if (!variadic) nfixed = n;
            IrSig *sig = ir_sig(ps->mod, ret, nfixed, types, variadic);
            inst->u.call.sig = sig;
            inst->u.call.nargs = n;
            inst->u.call.args = args;
            rtype = ret;
            if (rtype == IR_T_VOID) expects_result = false;
            break;
        }
        default:
            perr(ps, "unsupported instruction");
            return false;
    }

    if (expects_result) {
        if (!has_result) {
            perr(ps, "instruction '%s' produces a value and needs %%N =",
                 ir_op_name(op));
            return false;
        }
        if (rtype == IR_T_VOID) {
            perr(ps, "instruction '%s' has no result type", ir_op_name(op));
            return false;
        }
        if (!define_value(ps, inst, rid, rtype)) return false;
    } else {
        if (has_result) {
            perr(ps, "instruction '%s' does not produce a value", ir_op_name(op));
            return false;
        }
        inst->type = IR_T_VOID;
        inst->id = IR_NOVAL;
    }
    uint32_t nops = ir_inst_operands(inst, NULL, 0);
    if (nops) {
        IrVal *all = (IrVal *)malloc((size_t)nops * sizeof(IrVal));
        if (all) {
            ir_inst_operands(inst, all, nops);
            for (uint32_t k = 0; k < nops; k++) ensure_value(ps, all[k]);
            free(all);
        }
    }
    ir_inst_append(ps->block, inst);
    return !ps->failed;
}

static IrBlock *define_block(Parser *ps, const char *name) {
    for (uint32_t i = 0; i < ps->func->nblocks; i++)
        if (strcmp(ps->func->blocks[i]->label, name) == 0) {
            perr(ps, "duplicate block label '%s'", name);
            return NULL;
        }
    IrBlock *b = NULL;
    for (PendingBlock *p = ps->pending; p; p = p->next)
        if (strcmp(p->name, name) == 0) {
            b = p->block;
            break;
        }
    if (!b) {
        b = (IrBlock *)ir_alloc(ps->mod, sizeof *b);
        b->label = ir_strdup(ps->mod, name);
        b->func = ps->func;
    }
    func_append_block(ps->func, b);
    return b;
}

static bool parse_function_body(Parser *ps, const char *name, bool internal) {
    if (!expect_punct(ps, '(')) return false;
    IrType *params = NULL;
    uint32_t nparams = 0, capp = 0;
    if (!is_punct(ps, ')')) {
        for (;;) {
            IrType t;
            if (!parse_type(ps, &t)) return false;
            if (t == IR_T_VOID) {
                perr(ps, "void is not a parameter type");
                return false;
            }
            if (nparams == capp) {
                uint32_t nc = capp ? capp * 2 : 4;
                IrType *np = (IrType *)ir_alloc(ps->mod, (size_t)nc * sizeof(IrType));
                if (nparams) memcpy(np, params, (size_t)nparams * sizeof(IrType));
                params = np;
                capp = nc;
            }
            params[nparams++] = t;
            if (is_punct(ps, ',')) {
                advance(ps);
                continue;
            }
            break;
        }
    }
    if (!expect_punct(ps, ')')) return false;
    if (ps->cur.kind != T_ARROW) {
        perr(ps, "expected '->'");
        return false;
    }
    advance(ps);
    IrType ret;
    if (!parse_type(ps, &ret)) return false;
    IrSig *sig = ir_sig(ps->mod, ret, nparams, params, false);
    IrFunc *f = ir_module_func(ps->mod, name, sig, internal);
    ps->func = f;
    ps->pending = NULL;
    ps->block = NULL;
    if (!expect_punct(ps, '{')) return false;
    while (!is_punct(ps, '}')) {
        if (ps->cur.kind == T_EOF) {
            perr(ps, "unexpected end of input in function body");
            return false;
        }
        if (ps->cur.kind == T_IDENT && peek_at(ps, 1).kind == T_PUNCT &&
            peek_at(ps, 1).text[0] == ':') {
            char label[128];
            snprintf(label, sizeof label, "%s", ps->cur.text);
            advance(ps);
            advance(ps);
            IrBlock *b = define_block(ps, label);
            if (!b) return false;
            ps->block = b;
            continue;
        }
        if (!ps->block) {
            perr(ps, "instruction before the first block label");
            return false;
        }
        if (!parse_instruction(ps)) return false;
    }
    advance(ps);
    for (PendingBlock *p = ps->pending; p; p = p->next) {
        bool defined = false;
        for (uint32_t i = 0; i < f->nblocks; i++)
            if (f->blocks[i] == p->block) defined = true;
        if (!defined) {
            perr(ps, "undefined block '%s'", p->name);
            return false;
        }
    }
    ps->pending = NULL;
    ps->func = NULL;
    ps->block = NULL;
    return true;
}

static bool parse_declare(Parser *ps, bool internal) {
    bool variadic = false;
    while (ps->cur.kind == T_IDENT) {
        if (strcmp(ps->cur.text, "internal") == 0) {
            internal = true;
            advance(ps);
        } else if (strcmp(ps->cur.text, "variadic") == 0) {
            variadic = true;
            advance(ps);
        } else {
            break;
        }
    }
    char name[128];
    if (!parse_symbol(ps, name, sizeof name)) return false;
    if (!expect_punct(ps, '(')) return false;
    IrType *params = NULL;
    uint32_t nparams = 0, capp = 0;
    if (!is_punct(ps, ')')) {
        for (;;) {
            if (ps->cur.kind == T_DOTS) {
                variadic = true;
                advance(ps);
                break;
            }
            IrType t;
            if (!parse_type(ps, &t)) return false;
            if (t == IR_T_VOID) {
                perr(ps, "void is not a parameter type");
                return false;
            }
            if (nparams == capp) {
                uint32_t nc = capp ? capp * 2 : 4;
                IrType *np = (IrType *)ir_alloc(ps->mod, (size_t)nc * sizeof(IrType));
                if (nparams) memcpy(np, params, (size_t)nparams * sizeof(IrType));
                params = np;
                capp = nc;
            }
            params[nparams++] = t;
            if (is_punct(ps, ',')) {
                advance(ps);
                continue;
            }
            break;
        }
    }
    if (!expect_punct(ps, ')')) return false;
    if (ps->cur.kind != T_ARROW) {
        perr(ps, "expected '->'");
        return false;
    }
    advance(ps);
    IrType ret;
    if (!parse_type(ps, &ret)) return false;
    IrSig *sig = ir_sig(ps->mod, ret, nparams, params, variadic);
    IrFunc *f = ir_module_declare(ps->mod, name, sig);
    if (internal) f->is_internal = true;
    return true;
}

static bool parse_func(Parser *ps, bool internal) {
    if (is_ident(ps, "internal")) {
        internal = true;
        advance(ps);
    }
    char name[128];
    if (!parse_symbol(ps, name, sizeof name)) return false;
    return parse_function_body(ps, name, internal);
}

static bool parse_global(Parser *ps, bool is_extern, bool is_const, bool is_internal) {
    char name[128];
    if (!parse_symbol(ps, name, sizeof name)) return false;
    if (!expect_ident(ps, "align")) return false;
    uint32_t align;
    if (!parse_u32(ps, &align)) return false;
    if (!expect_ident(ps, "size")) return false;
    if (ps->cur.kind != T_INT || ps->cur.ival < 0) {
        perr(ps, "expected a global size");
        return false;
    }
    uint64_t size = (uint64_t)ps->cur.ival;
    advance(ps);
    char *ptr_init = NULL;
    if (is_ident(ps, "ptr")) {
        advance(ps);
        char target[128];
        if (!parse_symbol(ps, target, sizeof target)) return false;
        ptr_init = ir_strdup(ps->mod, target);
    }
    uint8_t *data = NULL;
    uint32_t dlen = 0, dcap = 0;
    if (is_ident(ps, "data")) {
        advance(ps);
        while (ps->cur.kind == T_INT) {
            if (ps->cur.ival < 0 || ps->cur.ival > 255) {
                perr(ps, "global data byte out of range");
                return false;
            }
            if (dlen == dcap) {
                uint32_t nc = dcap ? dcap * 2 : 16;
                uint8_t *nd = (uint8_t *)ir_alloc(ps->mod, nc);
                if (dlen) memcpy(nd, data, dlen);
                data = nd;
                dcap = nc;
            }
            data[dlen++] = (uint8_t)ps->cur.ival;
            advance(ps);
        }
        if (!dlen) {
            perr(ps, "expected bytes after 'data'");
            return false;
        }
    }
    IrGlobal *g = ir_module_global(ps->mod, name, size, align, is_const, is_extern,
                                   data, dlen);
    g->is_internal = is_internal;
    g->ptr_init = ptr_init;
    return true;
}

IrModule *ir_parse_module(const char *text, IrParseError *err) {
    Parser ps;
    memset(&ps, 0, sizeof ps);
    ps.err = err;
    if (err) {
        err->line = 0;
        err->col = 0;
        err->msg[0] = 0;
    }
    ps.mod = ir_module_new();
    ps.lx.p = text;
    ps.lx.line = 1;
    ps.lx.col = 1;
    advance(&ps);
    if (!expect_ident(&ps, "module")) goto fail;
    if (!expect_punct(&ps, '{')) goto fail;
    while (!is_punct(&ps, '}') && ps.cur.kind != T_EOF) {
        bool is_extern = false, is_const = false, is_internal = false;
        while (ps.cur.kind == T_IDENT &&
               (strcmp(ps.cur.text, "extern") == 0 ||
                strcmp(ps.cur.text, "const") == 0 ||
                strcmp(ps.cur.text, "internal") == 0)) {
            if (strcmp(ps.cur.text, "extern") == 0) is_extern = true;
            if (strcmp(ps.cur.text, "const") == 0) is_const = true;
            if (strcmp(ps.cur.text, "internal") == 0) is_internal = true;
            advance(&ps);
        }
        if (is_ident(&ps, "global")) {
            advance(&ps);
            if (!parse_global(&ps, is_extern, is_const, is_internal)) goto fail;
        } else if (is_ident(&ps, "declare")) {
            if (is_extern || is_const) {
                perr(&ps, "unexpected modifier on declare");
                goto fail;
            }
            advance(&ps);
            if (!parse_declare(&ps, is_internal)) goto fail;
        } else if (is_ident(&ps, "func")) {
            if (is_extern || is_const) {
                perr(&ps, "unexpected modifier on func");
                goto fail;
            }
            advance(&ps);
            if (!parse_func(&ps, is_internal)) goto fail;
        } else {
            perr(&ps, "expected global, declare or func");
            goto fail;
        }
    }
    if (ps.cur.kind == T_EOF) {
        perr(&ps, "unexpected end of input: missing '}'");
        goto fail;
    }
    advance(&ps);
    if (ps.cur.kind != T_EOF) {
        perr(&ps, "trailing text after module");
        goto fail;
    }
    return ps.mod;
fail:
    if (err && err->msg[0] == 0) {
        err->line = ps.cur.line;
        err->col = ps.cur.col;
        snprintf(err->msg, sizeof err->msg, "parse error");
    }
    ir_module_free(ps.mod);
    return NULL;
}
