// Tandem's own typed SSA intermediate representation (docs/without-llvm.md §1).
//
// Shape: typed SSA over a flat list of basic blocks per function. Every value is
// a numbered virtual register (`IrVal`, printed `%N`) with an `IrType`.
// Signedness is an operation property (`sdiv`/`udiv`, `slt`/`ult`), never part
// of the type. There are no aggregate SSA values: structs, arrays and strings
// stay memory layouts behind `ptr`, and local storage is an `alloca` slot in a
// function's entry block.
//
// Storage: everything (module, functions, blocks, instructions, name strings,
// signatures, operand arrays) is allocated from the module's arena. An
// `IrModule` is freed as one unit by `ir_module_free`. There is no per-node
// free; passes that rewrite the tree unlink/insert instructions with the
// helpers below.
//
// Canonical text form. `ir_print_module` emits it and `ir_parse_module` reads
// it back. One instruction per line, blocks labelled `name:`, commas and
// parentheses as punctuation:
//
//   module {
//     global @counter align 8 size 8
//     const global @msg align 1 size 5 data 104 101 108 108 111
//     extern global @ext align 8 size 8
//     declare @exit(i64) -> void
//     declare variadic @tandem_printf(ptr, ...) -> i32
//     func @main() -> i64 {
//     entry:
//       %0 = const i64 42
//       %1 = const i64 %0              ; never emitted; constants carry a literal
//       %2 = add i64 %0, %0
//       %3 = icmp slt i64 %2, %0
//       condbr %3, yes, no
//     yes:
//       ret i64 %0
//     no:
//       ret i64 %2
//     }
//   }
//
// Instruction spellings (result type is explicit wherever it is not forced):
//
//   %v = const <ty> <lit>                 literals: signed decimal int; f64 as
//                                         C99 hex float (%a), inf/-inf/nan;
//                                         ptr "null"
//   %v = <binop> <ty> %a, %b              add sub mul sdiv udiv srem urem and or
//                                         xor shl lshr ashr fadd fsub fmul fdiv
//                                         frem
//   %v = neg|fneg <ty> %a
//   %v = icmp <pred> %a, %b               eq ne slt sle sgt sge ult ule ugt uge
//   %v = fcmp <pred> %a, %b               oeq one olt ole ogt oge ueq une ult ule
//                                         ugt uge ord uno
//   %v = <conv> %a to <ty>                trunc zext sext sitofp uitofp fptosi
//                                         fptoui
//   %v = inttoptr %a                      i64 -> ptr
//   %v = ptrtoint %a                      ptr -> i64
//   %v = bitcast %a to <ty>               same-width i64 <-> f64
//   %v = alloca <bytes> align <align>
//   %v = load <ty> %ptr align <align>
//   store %val, %ptr align <align>        stored width is %val's type
//   %v = gep %base, %off                  byte offset; %off is i64
//   %v = global @name
//   memcpy %dst, %src, %len align <align>
//   memset %dst, %val, %len align <align>
//   br bb
//   condbr %c, yes, no
//   switch %v, default_bb [ 0 -> bb1, 1 -> bb2 ]
//   ret void   |   ret <ty> %v
//   unreachable
//   %v = phi <ty> [%a, bb1], [%b, bb2]
//   %v = call [pure] [safepoint] [tail] @name(<arg>...) -> <ty>
//   %v = calli [pure] [safepoint] [tail] %fn(<arg>...) -> <ty>
//                                         (always includes `-> <ty>`, void too)
//   memcpy/memset arguments take i8 values for the byte; switch cases are
//   preserved in text order.
//
// Calls carry their explicit signature through the arguments' types; a variadic
// call separates fixed from variadic arguments with `|`:
//
//   %v = call @tandem_printf(ptr %0 | i64 %1, f64 %2) -> i32
//
// A call whose result type is void is written without `%v =`. Function
// parameter values are the first values of the function in declaration order
// (`%0`, `%1`, ...). Block labels must be unique in a function; the first
// block is the entry block. Comments start with `;` and run to end of line.

#ifndef TANDEM_IR_H
#define TANDEM_IR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

typedef struct IrModule IrModule;
typedef struct IrFunc IrFunc;
typedef struct IrBlock IrBlock;
typedef struct IrInst IrInst;
typedef struct IrGlobal IrGlobal;
typedef struct IrSig IrSig;

// A function-local virtual register. Parameters take the first ids in
// declaration order; each result-producing instruction takes the next id.
typedef uint32_t IrVal;
#define IR_NOVAL ((IrVal)0xffffffffu)

// ---- types ---------------------------------------------------------------

typedef enum {
    IR_T_VOID = 0,
    IR_T_I1,
    IR_T_I8,
    IR_T_I16,
    IR_T_I32,
    IR_T_I64,
    IR_T_F64,
    IR_T_PTR,
    IR_T_COUNT
} IrType;

const char *ir_type_name(IrType t);
int ir_type_from_name(const char *s); // -1 when unknown
int ir_type_bits(IrType t);           // 0 for void; 64 for i64/f64/ptr
int ir_type_bytes(IrType t);          // void 0, i1/i8 1, i16 2, i32 4, i64/f64/ptr 8
int ir_type_align(IrType t);
bool ir_type_is_int(IrType t);        // i1..i64
bool ir_type_is_float(IrType t);      // f64
bool ir_type_is_scalar(IrType t);     // everything but void

// ---- opcodes -------------------------------------------------------------

typedef enum {
    IR_CONST = 0,
    IR_ADD, IR_SUB, IR_MUL, IR_SDIV, IR_UDIV, IR_SREM, IR_UREM,
    IR_AND, IR_OR, IR_XOR, IR_SHL, IR_LSHR, IR_ASHR,
    IR_FADD, IR_FSUB, IR_FMUL, IR_FDIV, IR_FREM,
    IR_NEG, IR_FNEG,
    IR_ICMP, IR_FCMP,
    IR_TRUNC, IR_ZEXT, IR_SEXT, IR_SITOFP, IR_UITOFP, IR_FPTOSI, IR_FPTOUI,
    IR_INTOP, IR_PTRTOI, IR_BITCAST,
    IR_ALLOCA, IR_LOAD, IR_STORE, IR_GEP, IR_GLOBAL, IR_MEMCPY, IR_MEMSET,
    IR_BR, IR_CONDBR, IR_SWITCH, IR_RET, IR_UNREACHABLE, IR_PHI,
    IR_CALL, IR_CALLI,
    IR_OP_COUNT
} IrOp;

const char *ir_op_name(IrOp op);
int ir_op_from_name(const char *s); // -1 when unknown
bool ir_op_is_terminator(IrOp op);
bool ir_op_is_binary(IrOp op);      // two-operand arithmetic/bitwise; no cmp
bool ir_op_is_float_binary(IrOp op);
bool ir_op_is_conversion(IrOp op);
bool ir_op_has_result(IrOp op);     // produces a value unless type is void

// ---- comparison predicates ----------------------------------------------

typedef enum {
    IR_ICMP_EQ = 0, IR_ICMP_NE,
    IR_ICMP_SLT, IR_ICMP_SLE, IR_ICMP_SGT, IR_ICMP_SGE,
    IR_ICMP_ULT, IR_ICMP_ULE, IR_ICMP_UGT, IR_ICMP_UGE,
    IR_FCMP_OEQ, IR_FCMP_ONE, IR_FCMP_OLT, IR_FCMP_OLE, IR_FCMP_OGT, IR_FCMP_OGE,
    IR_FCMP_UEQ, IR_FCMP_UNE, IR_FCMP_ULT, IR_FCMP_ULE, IR_FCMP_UGT, IR_FCMP_UGE,
    IR_FCMP_ORD, IR_FCMP_UNO,
    IR_PRED_COUNT
} IrPred;

const char *ir_pred_name(IrPred p);
int ir_pred_from_name(const char *s); // -1 when unknown

// ---- call flags ----------------------------------------------------------

enum {
    IR_CALL_PURE = 1u << 0,      // no side effects; may be reordered or removed
    IR_CALL_SAFEPOINT = 1u << 1, // collector safepoint: may move or collect
    IR_CALL_TAIL = 1u << 2,      // tail position (emitter may jump)
    IR_CALL_NO_FAST = 1u << 3    // call the runtime directly; no inline fast path
};

// ---- signatures and globals ---------------------------------------------

struct IrSig {
    IrType ret;
    IrType *params; // fixed parameter types (arena)
    uint32_t nparams;
    bool variadic;
};

typedef struct IrGlobal {
    const char *name;
    uint64_t size;
    uint32_t align;
    bool is_const;    // read-only data
    bool is_extern;   // declaration only, no storage emitted here
    bool is_internal; // internal linkage
    const uint8_t *init; // NULL -> zero-initialised; otherwise init_len bytes
    uint32_t init_len;
    const char *ptr_init; // pointer slot initialised to this symbol, or NULL
    struct IrGlobal *next;
} IrGlobal;

// ---- instructions --------------------------------------------------------

typedef struct IrCase {
    int64_t key;
    IrBlock *dest;
} IrCase;

typedef struct IrPhiArm {
    IrVal val;
    IrBlock *block;
} IrPhiArm;

struct IrInst {
    IrOp op;
    IrType type;   // result type; IR_T_VOID when the instruction yields nothing
    IrVal id;      // result value id; IR_NOVAL when there is no result
    IrBlock *block;
    IrInst *prev, *next;

    union {
        struct {
            int64_t i;   // raw low bits for integer types, sign-extended print
            double f;    // f64
            bool is_null; // ptr null
        } c;
        struct { IrVal a, b; } bin; // binary; unary uses `a`
        struct { IrPred pred; IrVal a, b; } cmp;
        struct { IrVal v; } conv;
        struct { uint32_t bytes, align; } alloca;
        struct { IrVal ptr; uint32_t align; } load;
        struct { IrVal ptr, val; uint32_t align; } store;
        struct { IrVal base, off; } gep;
        struct { const char *name; } global;
        struct { IrVal dst, src, len; uint32_t align; } memcpy;
        struct { IrVal dst, val, len; uint32_t align; } memset;
        struct { IrBlock *dest; } br;
        struct { IrVal cond; IrBlock *t, *f; } condbr;
        struct {
            IrVal val;
            IrBlock *def;
            IrCase *cases;
            uint32_t ncases;
        } sw;
        struct { IrVal val; } ret; // IR_NOVAL for a void return
        struct {
            IrPhiArm *arms;
            uint32_t narms;
        } phi;
        struct {
            const char *callee; // IR_CALL: symbol name; NULL for IR_CALLI
            IrVal callee_val;   // IR_CALLI: function pointer value
            IrSig *sig;
            IrVal *args;
            uint32_t nargs;
            uint32_t flags;
        } call;
    } u;
};

// ---- blocks and functions ------------------------------------------------

struct IrBlock {
    const char *label;
    int id; // index in the owning function's block array
    IrFunc *func;
    IrInst *first;
    IrInst *last;
    uint32_t ninst;
};

typedef struct IrValInfo {
    IrType type;
    IrInst *def;    // NULL for a parameter
    IrBlock *block; // NULL for a parameter
} IrValInfo;

struct IrFunc {
    const char *name;
    IrSig *sig;
    IrModule *mod;
    bool is_internal;
    bool is_decl; // declaration only: no blocks
    IrBlock **blocks;
    uint32_t nblocks, cap_blocks;
    IrVal *params; // parameter value ids (0 .. nparams-1)
    uint32_t nparams;
    IrValInfo *values;
    uint32_t nvalues, cap_values;
    struct IrFunc *next;
};

struct IrModule {
    IrGlobal *globals;
    IrGlobal *globals_tail;
    IrFunc *funcs;
    IrFunc *funcs_tail;
    bool core_tier; // lowered for the core tier: no collector, so slots hold no GC root
    void *arena; // chunk list, private to ir.c
};

// ---- module and arena ----------------------------------------------------

IrModule *ir_module_new(void);
void ir_module_free(IrModule *m);

// Arena allocation owned by the module; everything in the IR comes from here.
void *ir_alloc(IrModule *m, size_t size);
void *ir_realloc(IrModule *m, void *p, size_t old_size, size_t new_size);
char *ir_strdup(IrModule *m, const char *s);

IrSig *ir_sig(IrModule *m, IrType ret, uint32_t nparams, const IrType *params,
              bool variadic);
IrSig *ir_sig0(IrModule *m, IrType ret);

// Returns the existing function of that name when one is present (a later
// definition upgrades a declaration). is_decl marks a body-less declaration.
IrFunc *ir_module_declare(IrModule *m, const char *name, IrSig *sig);
IrFunc *ir_module_func(IrModule *m, const char *name, IrSig *sig, bool is_internal);
IrFunc *ir_module_find_func(const IrModule *m, const char *name);

IrGlobal *ir_module_global(IrModule *m, const char *name, uint64_t size,
                           uint32_t align, bool is_const, bool is_extern,
                           const void *init, uint32_t init_len);
IrGlobal *ir_module_find_global(const IrModule *m, const char *name);

// ---- blocks --------------------------------------------------------------

// Appends a block to the function. label may be NULL for a generated name
// ("entry" for the first block, "bbN" after it). The first block is the entry.
IrBlock *ir_block_new(IrFunc *f, const char *label);
IrBlock *ir_func_entry(const IrFunc *f);
IrBlock *ir_block_find(const IrFunc *f, const char *label);

// Number of predecessors of `b` (blocks whose terminator names it). Fills up to
// `cap` block pointers in function block order; returns the total count.
uint32_t ir_block_preds(const IrFunc *f, const IrBlock *b, IrBlock **out,
                        uint32_t cap);
// Number of successors of `b`. Fills up to `cap`; returns the total count.
// A repeated target in a switch is listed once.
uint32_t ir_block_succs(const IrBlock *b, IrBlock **out, uint32_t cap);

// Drops every block unreachable from the entry block, prunes phi arms that
// named them, renumbers the remaining blocks, and returns the number of
// instructions removed with the dead blocks.
uint32_t ir_remove_unreachable_blocks(IrFunc *f);

// ---- value queries -------------------------------------------------------

IrType ir_val_type(const IrFunc *f, IrVal v);
const IrInst *ir_val_def(const IrFunc *f, IrVal v);
IrBlock *ir_val_block(const IrFunc *f, IrVal v);
bool ir_val_is_param(const IrFunc *f, IrVal v);

// ---- instruction list helpers (for passes) -------------------------------

void ir_inst_insert_before(IrBlock *b, IrInst *before, IrInst *i);
void ir_inst_insert_after(IrBlock *b, IrInst *after, IrInst *i);
void ir_inst_append(IrBlock *b, IrInst *i);
void ir_inst_remove(IrInst *i);

// Value operands of an instruction (not block references). Fills up to `cap`,
// returns the total count.
uint32_t ir_inst_operands(const IrInst *i, IrVal *out, uint32_t cap);
// Replaces every value operand equal to `old` with `repl`, including phi arm
// values; returns how many were replaced.
uint32_t ir_inst_replace_operand(IrInst *i, IrVal old, IrVal repl);

// ---- builder -------------------------------------------------------------

typedef struct IrBuilder {
    IrModule *mod;
    IrFunc *func;
    IrBlock *block;    // current insertion block (NULL -> function has no block)
    IrInst *before;    // NULL -> append at end of `block`
    bool failed;       // set when a builder call had no block to insert into
} IrBuilder;

void ir_builder_init(IrBuilder *b, IrModule *mod, IrFunc *func);
void ir_builder_at(IrBuilder *b, IrBlock *block);     // append at end
void ir_builder_before(IrBuilder *b, IrInst *inst);   // insert before inst

// Constants. Integer constants are masked to their width and stored in u.c.i;
// f64 constants canonicalise NaN. ir_const_int accepts i1..i64.
IrInst *ir_const_int(IrBuilder *b, IrType t, int64_t v);
IrInst *ir_const_bool(IrBuilder *b, bool v);
IrInst *ir_const_f64(IrBuilder *b, double v);
IrInst *ir_const_null(IrBuilder *b);

// Arithmetic, bitwise and unary. Result type is the operand type; for
// float ops it must be f64.
IrInst *ir_bin(IrBuilder *b, IrOp op, IrVal a, IrVal c);
IrInst *ir_unary(IrBuilder *b, IrOp op, IrVal a);
IrInst *ir_icmp(IrBuilder *b, IrPred pred, IrVal a, IrVal c); // -> i1
IrInst *ir_fcmp(IrBuilder *b, IrPred pred, IrVal a, IrVal c); // -> i1
// op is IR_TRUNC/IR_ZEXT/IR_SEXT/IR_SITOFP/IR_UITOFP/IR_FPTOSI/IR_FPTOUI.
IrInst *ir_conv(IrBuilder *b, IrOp op, IrVal v, IrType to);
// Tagged value / pointer conversions: i64 <-> ptr.
IrInst *ir_inttoptr(IrBuilder *b, IrVal v); // -> ptr
IrInst *ir_ptrtoint(IrBuilder *b, IrVal v); // -> i64
// Same-width bit reinterpretation (i64 <-> f64), no instruction on x86-64.
IrInst *ir_bitcast(IrBuilder *b, IrVal v, IrType to);

// Memory. align must be 0 or a power of two; load/store size comes from the
// instruction type.
IrInst *ir_alloca(IrBuilder *b, uint32_t bytes, uint32_t align);
IrInst *ir_load(IrBuilder *b, IrVal ptr, IrType t, uint32_t align);
IrInst *ir_store(IrBuilder *b, IrVal ptr, IrVal val, uint32_t align);
IrInst *ir_gep(IrBuilder *b, IrVal base, IrVal byte_offset);
IrInst *ir_gep_const(IrBuilder *b, IrVal base, int64_t byte_offset);
IrInst *ir_global_addr(IrBuilder *b, const char *name);
IrInst *ir_memcpy(IrBuilder *b, IrVal dst, IrVal src, IrVal len, uint32_t align);
IrInst *ir_memset(IrBuilder *b, IrVal dst, IrVal byte, IrVal len, uint32_t align);

// Control flow.
IrInst *ir_br(IrBuilder *b, IrBlock *dest);
IrInst *ir_condbr(IrBuilder *b, IrVal cond, IrBlock *if_true, IrBlock *if_false);
IrInst *ir_switch(IrBuilder *b, IrVal val, IrBlock *def, const IrCase *cases,
                  uint32_t ncases);
IrInst *ir_ret(IrBuilder *b, IrVal v);
IrInst *ir_ret_void(IrBuilder *b);
IrInst *ir_unreachable(IrBuilder *b);
// Phis always sit at the top of a block, in creation order.
IrInst *ir_phi(IrBuilder *b, IrType t);
void ir_phi_add(IrInst *phi, IrVal val, IrBlock *from);

// Calls. sig carries the explicit signature; for calls flags are IR_CALL_*.
IrInst *ir_call(IrBuilder *b, const char *name, IrSig *sig, const IrVal *args,
                uint32_t nargs, uint32_t flags);
IrInst *ir_calli(IrBuilder *b, IrVal callee, IrSig *sig, const IrVal *args,
                 uint32_t nargs, uint32_t flags);

// ---- canonical text ------------------------------------------------------

void ir_print_module(FILE *out, const IrModule *m);
void ir_print_func(FILE *out, const IrFunc *f);
void ir_print_inst(FILE *out, const IrInst *i);
char *ir_module_text(const IrModule *m); // malloc'd; caller frees

typedef struct IrParseError {
    int line;
    int col;
    char msg[160];
} IrParseError;

// Parses the canonical text form into a fresh module. Returns NULL and fills
// `err` (when non-NULL) on a lexical or structural error. It does not verify
// SSA properties; call ir_verify on the result.
IrModule *ir_parse_module(const char *text, IrParseError *err);

#endif
