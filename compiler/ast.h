// Abstract syntax tree, static types, symbols, classes, interfaces, modules.
//
// The parser fills in the syntactic fields; the analyser adds `t` (the static
// type it could prove), `sym` (the symbol a name resolves to), member and
// call targets, and inserts `check` nodes wherever a run-time type check is
// still needed. The code generator reads what the analyser left behind.

#ifndef TANDEM_AST_H
#define TANDEM_AST_H

#include "tandemc.h"

typedef struct Node Node;
typedef struct FnNode FnNode;
typedef struct ClassDecl ClassDecl;
typedef struct ClassField ClassField;
typedef struct EnumDecl EnumDecl;
typedef struct TypeAlias TypeAlias;
typedef struct IfaceDecl IfaceDecl;
typedef struct IfaceMember IfaceMember;
typedef struct Sym Sym;
typedef struct Scope Scope;
typedef struct Module Module;
typedef struct Ty Ty;
typedef struct TypeAnn TypeAnn;
typedef struct TypeParam TypeParam;
typedef struct Param Param;
typedef struct ImportSpec ImportSpec;
typedef struct ExportSpec ExportSpec;
typedef struct Program Program;
typedef struct ExportEntry ExportEntry;

VEC_DECL(NodeVec, Node *);
VEC_DECL(SymVec, Sym *);
VEC_DECL(ParamVec, Param *);
VEC_DECL(TyVec, Ty *);
VEC_DECL(StrVec, char *);
VEC_DECL(FnVec, FnNode *);
VEC_DECL(ClassFieldVec, ClassField *);
VEC_DECL(IfaceMemberVec, IfaceMember *);
VEC_DECL(IfaceVec, IfaceDecl *);
VEC_DECL(ClassVec, ClassDecl *);
VEC_DECL(ModuleVec, Module *);
VEC_DECL(ImportVec, ImportSpec *);
VEC_DECL(ExportVec, ExportSpec *);
VEC_DECL(IntVec, int);
VEC_DECL(TypeParamVec, TypeParam *);
VEC_DECL(TypeAnnVec, TypeAnn *);
VEC_DECL(TypeAnnVecVec, TypeAnnVec);
VEC_DECL(AliasVec, TypeAlias *);
VEC_DECL(TyVecVec, TyVec);

// ---- static types --------------------------------------------------------

// Member visibility. Enforced by the analyser; it has no runtime effect.
typedef enum { ACCESS_PUBLIC, ACCESS_PRIVATE, ACCESS_PROTECTED } Access;

typedef enum {
    TY_UNKNOWN,
    TY_NEVER,
    TY_NUMBER,
    TY_CHAR,
    TY_STRING,
    TY_BOOLEAN,
    TY_NULL,
    TY_UNDEFINED,
    TY_ARRAY,
    TY_TUPLE,
    TY_FN,
    TY_COROUTINE,
    TY_PROMISE,
    TY_UNION,
    TY_OBJECT,
    TY_CLASS,
    TY_INTERFACE,
    TY_ENUM,
    TY_PARAM,
    // A null-terminated byte buffer an FFI call reads or writes, and an opaque
    // machine pointer. Both are their own kind so a string cannot be passed
    // where a `cstring` is expected without saying so.
    TY_CSTRING,
    TY_PTR,
    // An exact unsigned 64-bit machine word, outside the numeric width
    // promotion rules, and a checked raw byte buffer or view.
    TY_WORD,
    TY_BUFFER,
} TyKind;

struct Ty {
    TyKind k;
    // TY_NUMBER: which numeric type this is. `bits` is 8, 16, 32 or 64 for an
    // integer width and 0 for the double; `signedInt` says whether an integer
    // type is signed. TY_CHAR is its own kind and holds no width: a char is one
    // Unicode scalar, which is not a machine width in any sense.
    int8_t bits;
    bool signedInt;
    Ty *elem;                    // array element type, promise value type
    Ty **options;                // union members
    int noptions;
    Ty **params;                 // function parameter types (NULL entries: unknown)
    int nparams;
    Ty **elems;                  // TY_TUPLE: one type per position
    int nelems;
    Ty *ret;
    bool gen;
    bool async;
    ClassDecl *cls;
    IfaceDecl *iface;
    // TY_OBJECT: the exact shape an object literal produced, keys sorted.
    // No fields means "some object": member accesses stay dynamic.
    char **objKeys;
    Ty **objVals;
    int nobj;
    // TY_OBJECT: an index signature (`Record<string, T>`): any key reads and
    // writes this type. A missing key is still undefined at run time.
    Ty *index;
    // TY_ENUM: the named enum `en`. Its values are numbers at run time and
    // carry the member name through the enum's reverse table.
    EnumDecl *en;
    // TY_PARAM: a generic type parameter. TY_CLASS / TY_INTERFACE: the type
    // arguments of a generic instantiation, e.g. Box<number>.
    TypeParam *tp;
    Ty **targs;
    int ntargs;
    // TY_FN: the annotations the parameters were declared with, and the count
    // of arguments the type accepts. Carrying the annotations is what lets a
    // call through a value check its arguments exactly as a direct call does,
    // run-time check included. `maxArgs == INT_MAX` with `minArgs == 0` means
    // the signature is not known (`typeof x === "function"`, a host method)
    // and nothing is checked.
    TypeAnn **paramAnns;
    int minArgs;
    int maxArgs;
    // TY_OBJECT built by `new Map<K, V>()`: the annotations its methods check
    // their arguments against. A bare `new Map()` leaves both NULL and every
    // member stays dynamic.
    TypeAnn *mapKeyAnn;
    TypeAnn *mapValAnn;
};

extern Ty *T_unknown;
extern Ty *T_never;
// The numeric types the language names: `i8`..`u64`, `f64`, and `char`.
extern Ty *T_i8, *T_u8, *T_i16, *T_u16, *T_i32, *T_u32, *T_i64, *T_u64;
extern Ty *T_word, *T_buffer;
extern Ty *T_f64;
extern Ty *T_char;
extern Ty *T_string;
extern Ty *T_boolean;
extern Ty *T_null;
extern Ty *T_undefined;
extern Ty *T_coroutine;
extern Ty *T_object;
extern Ty *T_cstring;
extern Ty *T_ptr;

void types_init(void);
Ty *ty_array(Ty *elem);
Ty *ty_tuple(Ty **elems, int n);
Ty *ty_promise(Ty *of);
Ty *ty_fn(Ty **params, int nparams, Ty *ret, bool gen, bool async);
Ty *ty_map(TypeAnn *key, TypeAnn *val);
Ty *ty_union(Ty **options, int n);
Ty *ty_class(ClassDecl *cls);
Ty *ty_interface(IfaceDecl *iface);
Ty *ty_enum(EnumDecl *decl);
Ty *ty_object(char **keys, Ty **vals, int n);
Ty *ty_record(Ty *value);
Ty *ty_param(TypeParam *tp);
Ty *ty_class_args(ClassDecl *cls, Ty **targs, int ntargs);
Ty *ty_subst(Ty *t, TypeParamVec *tps, Ty **args);
Ty *obj_field(Ty *obj, const char *key);
Ty *ty_join(Ty *a, Ty *b);
bool ty_same(Ty *a, Ty *b);
bool ty_is_subtype(Ty *a, Ty *b);
void ty_unify(Ty *want, Ty *have, TypeParamVec *tps, Ty **solved);
const char *ty_name(Ty *t);

// ---- C types (the extern surface) ---------------------------------------
//
// The type a C function's parameter or return has, as written in an `extern`
// declaration. Separate from TypeAnn because it is not a Tandem type: it
// describes a machine representation, and the mapper turns it into the Tandem
// value a call site has.
typedef enum {
    CT_VOID,
    CT_BOOL, // C `_Bool`: one byte, 0 or 1
    CT_I8, CT_U8, CT_I16, CT_U16, CT_I32, CT_U32, CT_I64, CT_U64,
    CT_F32,
    CT_F64,
    CT_CSTRING, // char *
    CT_PTR,     // void *: an address with no type
} CTypeKind;

typedef struct {
    CTypeKind k;
} CType;

VEC_DECL(CTypeVec, CType *);

// The C name of a type, for diagnostics and the IR.
const char *ctype_name(CType *t);
// The Tandem static type a call site sees for a value of this C type.
Ty *ctype_tandem_ty(CType *t);

// ---- type annotations ----------------------------------------------------

typedef enum {
    ANN_PRIM,
    ANN_ARRAY,
    ANN_TUPLE,
    ANN_UNION,
    ANN_FN,
    ANN_NAMED,
    ANN_ENUM,
} AnnKind;

typedef enum {
    // The numeric types. The integer widths carry their size and signedness;
    // `PRIM_F64` is the double, the one numeric type that is not an integer.
    PRIM_I8,
    PRIM_U8,
    PRIM_I16,
    PRIM_U16,
    PRIM_I32,
    PRIM_U32,
    PRIM_I64,
    PRIM_U64,
    PRIM_F64,
    // One Unicode scalar: a letter, stored whole rather than as a byte.
    PRIM_CHAR,
    PRIM_STRING,
    PRIM_BOOLEAN,
    PRIM_ANY,
    PRIM_VOID,
    PRIM_NULL,
    PRIM_UNDEFINED,
    PRIM_UNKNOWN,
    PRIM_CSTRING,
    PRIM_PTR,
    PRIM_WORD,
    PRIM_BUFFER,
} PrimName;

struct TypeAnn {
    AnnKind kind;
    int line;
    int col;
    union {
        PrimName prim;
        struct {
            TypeAnn *of;
        } array;
        struct {
            TypeAnn **elems;
            int n;
        } tuple;
        struct {
            TypeAnn **options;
            int n;
        } uni;
        struct {
            TypeAnn **params;
            int nparams;
            TypeAnn *ret;
        } fn;
        struct {
            EnumDecl *decl; // ANN_ENUM: the declaration the name refers to
        } en;
        struct {
            char *name; // possibly qualified: "ns.Name"
            ClassDecl *cls;
            IfaceDecl *iface;
            TypeParam *tparam; // a generic type parameter, when it names one
            bool record;       // the builtin `Record<K, V>`
            TypeAnnVec targs;  // type arguments of a generic class/interface
            // A `type` alias: what it expands to, after generic substitution.
            Ty *aliasTy;
            TypeAlias *alias;
        } named;
    } as;
};

struct TypeParam {
    char *name;
    TypeAnn *constraint;
    Ty *ty; // cached TY_PARAM
    int line;
    int col;
};

TypeAnn *ann_prim(PrimName name);
Ty *ann_to_ty(TypeAnn *ann);
char *ann_to_string(TypeAnn *ann);
bool ann_is_subtype(Ty *ty, TypeAnn *ann);
bool ann_is_disjoint(Ty *ty, TypeAnn *ann);
bool ty_is_numeric(Ty *ty);
bool ann_is_voidish(TypeAnn *ann);

// The annotation table the runtime checks against. Indices into `nodes` are
// what generated code passes to tandem_is; -1 means "anything".
typedef struct {
    int kind;
    int a;
    int b;
    int pad;
} AnnNode;

VEC_DECL(AnnNodeVec, AnnNode);

typedef struct {
    AnnNodeVec nodes;
    IntVec params;
    StrMap index; // annotation text -> node index
} AnnTable;

void ann_table_init(AnnTable *t);
void ann_table_free(AnnTable *t);
int ann_table_intern(AnnTable *t, TypeAnn *ann);

// Runtime annotation kinds (must match runtime/tandem.h).
enum {
    A_NUMBER = 1,
    A_STRING = 2,
    A_BOOLEAN = 3,
    A_VOID = 4,
    A_NULL = 5,
    A_UNDEFINED = 6,
    A_ANY = 7,
    A_ARRAY = 8,
    A_UNION = 9,
    A_FN = 10,
    A_CLASS = 11,
    A_INTERFACE = 12,
    A_OBJECT = 13,
    A_I8 = 14,
    A_U8,
    A_I16,
    A_U16,
    A_I32,
    A_U32,
    A_I64,
    A_U64,
    A_CHAR,
    A_CSTRING,
    A_PTR,
    A_WORD,
    A_BUFFER,
};

// ---- constants -----------------------------------------------------------

typedef enum { CV_NUM, CV_STR, CV_BOOL, CV_NULL, CV_UNDEF } ConstKind;

typedef struct {
    ConstKind k;
    double num;
    char *str;
    size_t len;
    bool boolean;
} ConstValue;

// ---- symbols and scopes --------------------------------------------------

typedef enum {
    SYM_LET,
    SYM_CONST,
    SYM_FN,
    SYM_PARAM,
    SYM_FOR_VAR,
    SYM_FOR_OF_VAR,
    SYM_BUILTIN,
    SYM_HOST,
    SYM_CLASS,
    SYM_INTERFACE,
    SYM_MODULE,
    SYM_ALIAS, // a `type` declaration: a compile-time name, no run-time value
} SymKind;

struct Sym {
    int id;
    char *name;
    SymKind kind;
    TypeAnn *ann;
    Ty *ty;
    bool isConst;
    bool mutable_; // assigned somewhere after its declaration
    int refs;
    bool captured;     // referenced from inside a nested function: lives in a heap cell
    bool needsGlobal;  // module-level symbol that has to live in a global cell
    bool escapes;      // a function used as a value, not only called by name
    int callSites;
    FnNode *fn;
    // A `const` bound to an arrow function: the binding cannot be reassigned, so
    // a call by this name names the function the generic call arm would have
    // found in the slot. Kept apart from `fn`, which everywhere else is the
    // proof that a symbol is a declared function (SYM_FN) rather than a value.
    FnNode *constFn;
    Scope *scope;
    int declIdx;
    TypeAnn *checkedArray;
    int builtinId;
    char *hostName;
    ConstValue *constValue;
    // A `const` bound to an exact word, kept for compile-time exactness checks
    // on `w as <numeric>`.
    bool hasWordConst;
    uint64_t wordConst;
    bool dynamicCall;
    // Amortised string appending. `strAppend` is the final decision: this
    // symbol may hold a buffer tandem_str_append owns, so every other read of
    // it has to freeze that buffer first. The other three record the evidence,
    // collected by mark_program_string_appends in irgen.c.
    bool strAppend;
    bool strAppendSeen; // some `s = s + e` writes to it
    bool strAppendOk;   // every write is that pattern or a string
    bool strAppendInit; // declared with a string initialiser
    // `const n = a.length`, when nothing in the body can change n or a after
    // that line: the symbol then stands for a proven loop bound and an index
    // compared against it is in range for `a`. Set by mark_program_length_bounds
    // in irgen.c; NULL when the proof does not hold.
    Sym *lenOfArray;
    // The type of a symbol's declaration initialiser, kept so the first
    // analysis pass can start from it. See seed_symbol_types in analyze.c.
    Ty *seedTy;
    TyVec writes;
    bool inProgress;
    bool analyzed;
    Ty *retTy;
    ClassDecl *cls;
    IfaceDecl *iface;
    TypeAlias *alias; // for SYM_ALIAS
    Module *module; // for SYM_MODULE: the namespace it names
};

typedef enum { SCOPE_GLOBAL, SCOPE_MODULE, SCOPE_FUNCTION, SCOPE_BLOCK, SCOPE_FOR } ScopeKind;

// A name in a scope. It is not always the symbol's own name: an import can
// bind an exported symbol under a different name.
typedef struct {
    const char *name;
    Sym *sym;
} Binding;

VEC_DECL(BindingVec, Binding);

struct Scope {
    Scope *parent;
    BindingVec syms;
    FnNode *fn;
    ScopeKind kind;
    Module *module;
    // Name -> index into `syms`. Looking a name up by scanning the bindings
    // is quadratic in the size of a scope, and a module scope holds every
    // top-level declaration in the file.
    StrMap index;
};

Scope *scope_new(Scope *parent, FnNode *fn, ScopeKind kind);
Sym *scope_lookup(Scope *scope, const char *name);
Sym *scope_lookup_local(Scope *scope, const char *name);

// ---- functions -----------------------------------------------------------

struct Param {
    char *name;
    // What a diagnostic calls this parameter. A parameter written as a pattern
    // has a hidden name and no name of its own, so it answers with the shape of
    // the pattern rather than with the `$d` temporary it binds.
    const char *display;
    TypeAnn *ann;
    bool optional;
    bool rest;
    Node *def;
    int line;
    int col;
    Sym *sym;
    // The first parameter of a class member (or an interface method) whose type
    // is the declaring class: it names the receiver. It is not an argument: the
    // instance arrives as the call's receiver, and no call site passes it.
    bool isReceiver;
};

static inline const char *param_label(const Param *p) {
    return p->display ? p->display : p->name;
}

typedef struct {
    int id;
    SymVec captures;
    Ty *retTy;
    int minArgs;
    // Function#length: parameters before the first default, optional or rest
    // parameter. minArgs counts every required one, which differs once a
    // required parameter follows a defaulted one.
    int jsLength;
    int maxArgs; // INT_MAX when there is a rest parameter
    bool isMem;  // more than six parameters, or a rest parameter
    bool escapes;
    bool arityCheck;
    bool hasReturn;
    bool emitted; // set by the code generator once the function has been emitted
    bool alwaysInline; // a call-site arrow the emitter inlined into its loop
    int analyzedPass; // the analysis round this body was last analysed in, -1 if none
    ParamVec entryChecks;
} FnInfo;

struct FnNode {
    char *name;
    ParamVec params;
    TypeParamVec tparams; // generic type parameters
    TypeAnn *ret;
    Node *body; // always a block
    bool isAsync;
    bool isGenerator;
    bool isDecl;
    bool isArrow;
    int line;
    int col;
    Sym *sym;
    FnInfo *info;
    SymVec captures; // outer symbols this closure captures, filled by the resolver
    Sym *boundSym;   // the symbol a function expression is bound to, when assigned once
    Ty *t;
    Module *mod;
    // `extern "lib" fn name(...): T;`: a C function this program calls. It has
    // no body, its parameters carry C types in `cParams`, and a call to it is
    // emitted as a C ABI call. `externLib` is the name the linker is given as
    // `-l<name>`; "c" means the C library and needs no flag.
    bool isExtern;
    // `extern load "..."`: the symbol is bound on its first call through
    // dlopen rather than at link time.
    bool externLazy;
    char *externLib;
    CType *cRet;
    CTypeVec cParams;
    // A function declared inside an `extern module` block: its C ABI shape is
    // the module's, and a call to it goes through the C-ABI loader.
    struct ExternModule *cabi;
    // class members
    ClassDecl *owner;
    bool isStatic;
    bool isAbstract;
    bool isCtor;
    bool isGetter;
    bool isSetter;
    bool isFieldInit;
    bool isStaticInit;
    bool isSynthetic; // a constructor the compiler wrote, not one the author did
    bool overridden; // a subclass declares a member with the same name
    // The parameter that names the receiver, when the first parameter's type is
    // the class that declares this member. The body reaches its state through
    // that name; there is no keyword for it.
    Param *recvParam;
    Access access;  // member visibility, for class members
};

// ---- classes and interfaces ----------------------------------------------

struct ClassField {
    char *name;
    bool optional; // `x?: T`: the slot starts undefined and reads as T | undefined
    TypeAnn *ann;
    Node *init;
    int line;
    int col;
    int index;      // slot in the instance (or in the class's static block)
    bool isStatic;
    bool overridden; // a subclass declares a member with the same name
    Access access;
};

struct ClassDecl {
    char *name;
    TypeParamVec tparams; // generic type parameters
    char *parentName; // possibly qualified
    ClassDecl *parent;
    TypeAnnVec parentTargs; // type arguments of `extends Base<...>`
    StrVec ifaceNames;
    TypeAnnVecVec ifaceTargs; // per implements clause, parallel to ifaceNames
    IfaceVec ifaces;
    TyVecVec ifaceInst; // per implements clause, after resolution
    bool targsResolved;
    ClassFieldVec fields;  // own instance fields
    ClassFieldVec statics; // own static fields
    FnVec methods;        // own methods, accessors and the explicit constructor
    FnNode *ctor;         // the explicit constructor, if any
    int line;
    int col;
    Sym *sym;
    Ty *ty;
    Module *mod;
    Scope *scope;   // where the class was declared (for parent/interface names)
    bool idAssigned;
    bool isAbstract;
    int classId;
    int totalFields; // instance slots, inherited ones included
    FnNode *ctorFn;       // the constructor to call: explicit or synthesised
    FnNode *fieldInitFn;  // runs this class's instance field initialisers
    FnNode *staticInitFn; // runs this class's static field initialisers
    bool analyzed;
    bool emitted; // the class object has been created by generated code
    // A class the runtime provides (today only `Error`). The analyser builds
    // its declaration, so it types and subclasses like any other class, but its
    // class object and constructor are made at start-up in C: generated code
    // reads the object from `nativeGlobal` instead of creating it.
    bool isNative;
    const char *nativeGlobal;
};

// An enum declaration. The members are numbers; generated code also stores
// the reverse table (value to name) in the same object, so `String(c)` on an
// enum value and `Color[5]` both reach the name.
struct EnumDecl {
    char *name;
    StrVec members; // member names, in declaration order
    IntVec values;  // their numeric values, parallel to members
    int line;
    int col;
    Sym *sym;    // the const that holds the runtime table
    Ty *ty;      // cached TY_ENUM
    Module *mod;
};

// `type Id = string | number;` — a name for an annotation. It is erased: using
// the alias is exactly using what it names, and a diagnostic keeps the name.
struct TypeAlias {
    char *name;
    TypeParamVec tparams;
    TypeAnn *ann;
    Scope *scope; // where it was declared, for resolving its body
    int line;
    int col;
    Module *mod;
    Ty *ty;          // the resolved annotation, without type arguments
    bool resolving;  // guards a recursive alias
    bool resolved;
    bool exported;   // `export type X = ...`: an importing module may name it
};

struct IfaceMember {
    char *name;
    bool isMethod;
    bool optional;
    ParamVec params;
    Param *recvParam; // the receiver parameter, when the first one names the interface
    TypeAnn *ret; // method return type
    TypeAnn *ann; // property type
    int line;
    int col;
};

struct IfaceDecl {
    char *name;
    TypeParamVec tparams; // generic type parameters
    IfaceMemberVec members;
    int line;
    int col;
    Sym *sym;
    Ty *ty;
    Module *mod;
    int id;
};

// One `extern module greet from "./libgreet.so" { fn ...; }` declaration: a
// C-ABI module's declared interface. The functions are ordinary FnNodes with
// Tandem annotations and no body; `nsModule` is the synthetic namespace that
// makes `greet.add(...)` resolve to them.
typedef struct ExternModule {
    char *name;
    char *path;
    FnNode **fns;
    int nfns;
    int line;
    int col;
    int id;
    Module *nsModule;
    bool isCAbi;
} ExternModule;

// ---- nodes ---------------------------------------------------------------

typedef enum {
    // statements
    N_BLOCK,
    N_EXPR_STMT,
    N_DECL,
    N_FN_DECL,
    N_CLASS_DECL,
    N_IFACE_DECL,
    N_TYPE_ALIAS,
    N_EXTERN_DECL,
    N_EXTERN_MODULE,
    N_IF,
    N_WHILE,
    N_DO_WHILE,
    N_FOR,
    N_FOR_OF,
    N_SWITCH,
    N_CASE,
    N_DESTRUCTURE,
    N_RETURN,
    N_BREAK,
    N_CONTINUE,
    N_THROW,
    N_TRY,
    N_DEFER,
    N_EMPTY,
    // expressions
    N_NUM,
    N_STR,
    N_TEMPLATE,
    N_BOOL,
    N_NULL,
    N_UNDEF,
    N_NAME,
    N_ARRAY,
    N_OBJECT,
    N_SPREAD,
    N_REST,
    // A destructuring pattern over any iterable: an iterator over the source,
    // and one slot's next element.
    N_PAT_ITER,
    N_PAT_SLOT,
    N_NAMED_ARG,
    N_CALL,
    N_MEMBER,
    N_INDEX,
    N_UNARY,
    N_POSTFIX,
    N_BINARY,
    N_LOGICAL,
    N_TERNARY,
    N_ASSIGN,
    N_AWAIT,
    N_YIELD,
    N_CHECK,
    N_FN,
    N_NEW,
    N_THIS,
    N_SUPER_CALL,
    N_INSTANCEOF,
    N_OPT_CHAIN,
    N_LABEL, // `outer: for (...)`: a name a break or continue can target
    N_AS, // `expr as Type`: a compile-time assertion
    N_REGEX,
    N_IMPORT_EXPR,
    N_BORROW,
} NodeKind;

typedef enum { OP_NOT, OP_NEG, OP_TYPEOF, OP_INC, OP_DEC, OP_BNOT, OP_DELETE } UnOp;

typedef enum {
    OP_ADD,
    OP_SUB,
    OP_MUL,
    OP_DIV,
    OP_MOD,
    OP_LT,
    OP_GT,
    OP_LE,
    OP_GE,
    OP_EQ,
    OP_NE,
    OP_SEQ,
    OP_SNE,
    OP_AND,
    OP_OR,
    OP_NULLISH,
    OP_BAND,
    OP_BOR,
    OP_BXOR,
    OP_SHL,
    OP_SHR,
    OP_USHR,
    OP_IN,
    OP_ASSIGN,
} BinOp;

const char *op_text(BinOp op);

// How a member access was resolved.
typedef enum {
    MK_DYNAMIC = 0,   // looked up by name at run time
    MK_BUILTIN,       // builtin method on a string, array, number, ...
    MK_LENGTH,        // `.length` on a string or array, read inline
    MK_CORO_DONE,     // `.done` on a coroutine
    MK_HOST_PROP,     // property of a host object, e.g. terminal.size
    MK_FIELD,         // instance field, read inline
    MK_STATIC_FIELD,  // static field of a class
    MK_METHOD,        // instance method, called directly
    MK_STATIC_METHOD, // static method, called directly
    MK_GETTER,        // property with a getter
    MK_SETTER,        // property with a setter
    MK_ABSTRACT,      // abstract method: dispatched at run time
} MemberKind;

struct Node {
    NodeKind kind;
    int line;
    int col;
    Ty *t;
    Module *mod;
    // `unsafe { ... }`: a block whose calls into C are allowed. Everything
    // outside one is ordinary Tandem code, which cannot reach the boundary.
    bool unsafeBlock;
    union {
        struct {
            NodeVec items;
        } block; // N_BLOCK, N_ARRAY
        struct {
            Node *expr;
        } exprStmt;
        struct {
            bool isConst;
            bool exported;
            bool isDefault;
            char *name;
            TypeAnn *ann;
            Node *init;
            Sym *sym;
            bool enumTable; // the table `enum` generates, not something to check
        } decl;
        struct {
            FnNode *fn;
            bool exported;
            bool isDefault;
        } fnDecl;
        struct {
            ClassDecl *cls;
            bool exported;
            bool isDefault;
        } classDecl;
        struct {
            IfaceDecl *iface;
            bool exported;
        } ifaceDecl;
        struct {
            TypeAlias *alias;
            bool exported;
        } typeAlias;
        struct {
            FnNode *fn;
            bool exported;
        } externDecl;
        struct {
            ExternModule *mod;
            bool exported;
        } externModule;
        struct {
            Node *cond;
            Node *then;
            Node *els;
        } ifs;
        struct {
            Node *cond;
            Node *body;
        } whileLoop;
        struct {
            Node *body;
            Node *cond;
        } doWhile;
        struct {
            Node *init;
            Node *cond;
            Node *update;
            Node *body;
        } forLoop;
        struct {
            bool isConst;
            bool isAwait;
            char *name;
            TypeAnn *ann;
            Node *iter;
            Node *body;
            Sym *sym;
        } forOf;
        struct {
            Node *disc;
            NodeVec cases; // N_CASE clauses, in source order
        } switchStmt;
        // Desugared destructuring declaration: the items are ordinary
        // declarations, emitted in order and sharing the enclosing scope.
        struct {
            NodeVec items;
        } destructure;
        struct {
            Node *test;    // NULL for `default`
            NodeVec body;
        } caseClause;
        struct {
            Node *arg;
        } ret;
        struct {
            Node *arg;
        } throwStmt;
        struct {
            Node *body;      // try block
            Node *handler;   // catch block, or NULL
            Node *finalizer; // finally block, or NULL
            char *param;     // catch parameter name, or NULL
            Sym *sym;
        } tryStmt;
        struct {
            Node *body; // a block or an expression statement
        } deferStmt;
        struct {
            double value;
            // Written with a `.` or an exponent: the literal is the double's.
            // An integral literal is the default integer width (`i64`).
            bool frac;
            // Written with a trailing `w`: an exact 64-bit word literal, whose
            // value is `uval` and not the rounded double.
            bool isWord;
            uint64_t uval;
            // The literal as it was written, so a refusal can print the text
            // rather than a rounded double.
            char *text;
        } num;
        struct {
            char *value;
            size_t len;
        } str;
        // N_TEMPLATE: alternating N_STR chunks and interpolation expressions.
        // A template with n interpolations has 2n + 1 parts, starting and
        // ending with a (possibly empty) string chunk.
        struct {
            NodeVec parts;
        } templateLit;
        struct {
            bool value;
        } boolean;
        struct {
            char *value;
            Sym *sym;
        } name;
        struct {
            Node *arg;
        } spread;
        // `f(name: value)`: rewritten to a positional argument once the
        // callee's parameter names are known.
        struct {
            char *name;
            Node *value;
        } namedArg;
        // The `...rest` of a destructuring pattern. For an object, `keys` are
        // the names already taken by earlier entries; for an array, `from` is
        // the first index left, unless `iter` is set: then `source` is the
        // pattern's iterator and the rest is what it has left.
        struct {
            Node *source;
            bool object;
            bool iter;
            int from;
            StrVec keys;
        } rest;
        // The iterator an array pattern reads, and one slot of it. `source` and
        // `index` are there for the slot's static type: the checker reads them
        // the way it reads an index, the runtime steps the iterator.
        struct {
            Node *source;
        } patIter;
        struct {
            Node *iter;
            Node *source;
            Node *index;
        } patSlot;
        // N_OBJECT: an object literal. keys[i] names values[i]; keys are
        // unique after analysis (a later duplicate wins).
        struct {
            StrVec keys;
            NodeVec values;
        } objectLit;
        struct {
            Node *callee;
            NodeVec args;
            TypeAnnVec targs; // explicit type arguments: id<number>(x)
            FnNode *target;   // the function to call directly, when known
            int methodId;     // builtin method id, 0 when none
            int builtinId;    // builtin function id, 0 when none
            bool methodSelf;  // `target` is a class method: its receiver is callee->object
            bool optional;    // `fn?.()`
        } call;
        struct {
            Node *object;
            char *prop;
            MemberKind memberKind;
            int methodId;    // MK_BUILTIN
            int lengthOf;    // MK_LENGTH: 1 string, 2 array
            int fieldIndex;  // MK_FIELD, MK_STATIC_FIELD
            FnNode *fn;      // MK_METHOD, MK_STATIC_METHOD, MK_GETTER, MK_SETTER
            ClassDecl *owner;
            bool optional;   // `obj?.prop`
            bool mayBeMissing; // optional interface member: absent reads undefined
        } member;
        struct {
            Node *object;
            Node *index;
            bool optional;   // `obj?.[index]`
        } index;
        struct {
            UnOp op;
            Node *arg;
        } unary;
        struct {
            UnOp op;
            Node *arg;
        } postfix;
        struct {
            BinOp op;
            Node *left;
            Node *right;
        } binary;
        struct {
            BinOp op;
            Node *left;
            Node *right;
        } logical;
        struct {
            Node *cond;
            Node *then;
            Node *els;
        } ternary;
        struct {
            BinOp op; // OP_ASSIGN, or the operator of a compound assignment
            Node *target;
            Node *value;
            bool compound; // the analyser already rewrote `value` into `target op value`
        } assign;
        struct {
            Node *arg;
        } awaitExpr;
        struct {
            Node *arg;
            bool delegate;
        } yieldExpr;
        struct {
            Node *expr;
            TypeAnn *ann;
            char *what;
        } check;
        struct {
            FnNode *fn;
        } fnExpr;
        struct {
            Node *callee;
            NodeVec args;
            ClassDecl *cls; // the class to instantiate, when known
            bool dynamic;
            int builtinId; // `new RegExp(...)`: the builtin constructor, 0 otherwise
            TypeAnnVec targs; // explicit type arguments: new Box<number>()
        } newExpr;
        struct {
            ClassDecl *cls;
            bool isStatic;
            bool isSuper;
        } thisExpr;
        struct {
            NodeVec args;
            FnNode *target; // the parent constructor
            ClassDecl *cls; // the class whose constructor is running
        } superCall;
        struct {
            Node *value;
            Node *clsExpr;
            ClassDecl *cls; // the class to test against, when known
        } instanceOf;
        struct {
            Node *expr;
            bool mutable;
        } borrow;
        struct {
            Node *expr; // the whole postfix chain, containing `?.` accesses
        } optChain;
        struct {
            char *name;
            Node *stmt;
        } label;
        struct {
            char *label; // N_BREAK, N_CONTINUE: the loop named, or NULL
        } jump;
        struct {
            Node *expr;
            TypeAnn *ann;
        } asExpr;
        struct {
            char *pattern;
            char *flags;
        } regex;
        struct {
            Node *spec;    // the specifier expression
            Module *target; // set when the specifier is a string literal
        } importExpr;
    } as;
};

// ---- modules -------------------------------------------------------------

typedef enum {
    IMPORT_NAMED,
    IMPORT_NAMESPACE,
    IMPORT_DEFAULT,
    IMPORT_SIDE_EFFECT,
} ImportKind;

typedef struct {
    char *name;
    char *alias;
    Sym *sym;
} ImportName;

VEC_DECL(ImportNameVec, ImportName);

struct ImportSpec {
    ImportKind kind;
    char *path; // as written
    Module *target;
    ImportNameVec names;
    char *nsName;
    int line;
    int col;
};

struct ExportSpec {
    char *name;  // the name exported
    char *local; // the local name it is bound to
    Sym *sym;
    Module *from; // for `export { x } from "./m.tdm"`
    bool resolving; // guards against a cycle of re-exports
    bool wildcard;  // `export * from "./m.tdm"`
    bool namespace; // `export * as name from "./m.tdm"`
    int line;
    int col;
};

// One name a module exposes through its namespace object, after wildcard
// re-exports have been flattened. `sym` may be a SYM_MODULE, which means the
// value is another module's namespace object.
struct ExportEntry {
    char *name;
    Sym *sym;
    int line; // where the export names it, for a shared build's diagnostics
    int col;
};

VEC_DECL(ExportEntryVec, ExportEntry);

// Runtime tiers: core is the language itself with no runtime linked; alloc adds
// the heap, strings, arrays and the collector; std is the full runtime.
typedef enum { TIER_CORE = 0, TIER_ALLOC = 1, TIER_STD = 2 } TandemTier;

struct Module {
    char *path; // canonical path
    char *source;
    Program *prog;
    NodeVec body;
    ImportVec imports;
    ExportVec exports;
    ExportEntryVec nsExports; // the flattened namespace object contents
    AliasVec aliases;         // `type` declarations, in source order
    Sym *defaultSym;
    Scope *scope;
    int id;
    bool loading;
    bool visited;
    // -1 when the module carries no tier attribute; otherwise TIER_CORE,
    // TIER_ALLOC or TIER_STD from a leading `#![no_std]` / `#![tier = "..."]`.
    int tierAttr;
    // The synthetic namespace of an `extern module` declaration; it has no
    // body and cannot be compiled or used as a value.
    bool isCAbiModule;
    Module *next;
};

struct Program {
    ModuleVec modules;  // every module, in load order (the entry file first)
    ModuleVec initOrder; // dependency order, entry file last
    Module *mainModule;
    Scope *root;
    SymVec syms;
    ClassVec classes; // every class declaration, nested ones included
    int nextClassId;
    int nextIfaceId;
    // The `extern "lib"` names this program declares, deduplicated: the linker
    // gets one -l<name> each, and `-L` for every directory on `libDirs`.
    StrVec externLibs;
    StrVec libDirs;
};

const char *module_basename(const Module *m);
void module_init_order(Program *prog);
char *package_find_dir(const char *from, const char *name, Buf *searched);

bool class_is_subclass(ClassDecl *c, ClassDecl *base);
bool class_implements(ClassDecl *c, IfaceDecl *iface);

// ---- front end -----------------------------------------------------------

typedef enum {
    TOK_NUM,
    TOK_STR,
    TOK_NAME,
    TOK_KW,
    TOK_PUNC,
    TOK_OP,
    // Template literals: ` text ${ expr } text ` lexes as
    // TOK_TPL_START TOK_STR (TOK_TPL_EXPR_START ...tokens... TOK_TPL_EXPR_END
    // TOK_STR)* TOK_TPL_END.
    TOK_TPL_START,
    TOK_TPL_EXPR_START,
    TOK_TPL_EXPR_END,
    TOK_TPL_END,
    TOK_REGEX,
    // Emitted only by lex_format(): a // or /* */ comment, kept so a
    // formatter can print it back where it was. The parser never sees one.
    TOK_COMMENT,
    TOK_EOF,
} TokType;

typedef struct {
    TokType type;
    double num;
    uint64_t uval;
    bool isWord;
    char *text;
    size_t len;
    int line;
    int col;
    // Byte range of the literal in the source, for strings, regular
    // expressions, template literals and comments. `text` holds their decoded
    // value, which is not always what was written (`"\x41"` decodes to `A`),
    // so anything that prints source back has to copy these bytes instead.
    size_t off;
    size_t end;
} Token;

VEC_DECL(TokenVec, Token);

void lex(const char *source, const char *file, TokenVec *out);
// The NULL-terminated keyword table: what completion offers besides names.
const char *const *lexer_keywords(void);
// The same tokenizer, keeping comments as TOK_COMMENT tokens and recording the
// byte range of every literal. Used by `tandem fmt`.
void lex_format(const char *source, const char *file, TokenVec *out);
void parse_module(Module *mod, const TokenVec *tokens);

Module *module_load(Program *prog, const char *path, const char *importedFrom,
                    int line, int col);
Module *module_load_optional(Program *prog, const char *path,
                             const char *importedFrom, int line, int col);
Module *module_find(Program *prog, const char *canonical_path);

typedef struct {
    Program *prog;
    AnnTable anns;
    FnVec functions;
    SymVec syms;
    IntVec classIds;
    IntVec ifaceIds;
    bool hasThrow;
    // Somewhere in the program an object is built through a callee the checker
    // could not resolve (`new cls(...)` on a value), so a constructor's own
    // parameters must still be checked: no call site can vouch for it.
    bool hasDynamicNew;
} Analyzed;

// ---- shared library surfaces --------------------------------------------

// One loadable symbol a `tandem build --shared` exports: its name, whether it
// is a function or a constant, the function when it is one, and the signature
// text a caller states when it loads it.
typedef struct DynExport DynExport;
typedef struct DynSurface DynSurface;

// The entry module's export list, validated: every exported function fully
// annotated, no coroutine and no class. Refuses at compile time what cannot
// cross safely.
DynSurface *dyn_surface(Analyzed *a);
// The text the library carries: magic, ABI, runtime version, and one line per
// export. This is what a loader reads out of the file before it loads it.
void dyn_surface_manifest(DynSurface *s, Buf *out);
int dyn_surface_len(DynSurface *s);
DynExport *dyn_surface_at(DynSurface *s, int i);
const char *dyn_export_name(DynExport *e);
const char *dyn_export_sig(DynExport *e);
FnNode *dyn_export_fn(DynExport *e);
Sym *dyn_export_sym(DynExport *e);
bool dyn_export_is_fn(DynExport *e);
// The manifest a compiled library carries, read from the file; NULL when the
// file is not a Tandem library. `tandem exports` prints it.
char *dyn_manifest_in_file(const char *path);
int exports_command(const char *path, bool json);

// The C-ABI surface of `tandem build --c-shared` (docs/c-abi-modules.md): the
// exports whose Tandem types have a C ABI spelling.
typedef struct CAbiExport CAbiExport;
typedef struct CAbiSurface CAbiSurface;
// The C ABI kinds, numbered to match CABI_KIND_* in runtime/cabi.c.
typedef enum {
    CABIK_I8 = 0, CABIK_U8 = 1, CABIK_I16 = 2, CABIK_U16 = 3,
    CABIK_I32 = 4, CABIK_U32 = 5, CABIK_I64 = 6, CABIK_U64 = 7,
    CABIK_F64 = 8, CABIK_BOOL = 9, CABIK_CHAR = 10,
    CABIK_VOID = 11, CABIK_STRING = 12, CABIK_CSTRING = 13,
    CABIK_PTR = 14, CABIK_SLICE = 15, CABIK_CALLBACK = 16,
} CAbiKind;
// The shape of a C function pointer passed to a Tandem export: a scalar,
// string, cstring or ptr parameter list and a scalar or void return. The
// pointer is valid only for the call that receives it.
typedef struct CAbiCallSig {
    int nparams;
    CAbiKind *params;
    CAbiKind ret;
} CAbiCallSig;
CAbiSurface *cabi_surface(Analyzed *a);
int cabi_surface_len(CAbiSurface *s);
CAbiExport *cabi_surface_at(CAbiSurface *s, int i);
const char *cabi_export_name(CAbiExport *e);
const char *cabi_export_symbol(CAbiExport *e);
const char *cabi_export_sig(CAbiExport *e);
FnNode *cabi_export_fn(CAbiExport *e);
const char *cabi_surface_module(CAbiSurface *s);
int cabi_export_nparams(CAbiExport *e);
CAbiKind cabi_export_ret(CAbiExport *e);
CAbiKind cabi_export_ret_elem(CAbiExport *e);
CAbiKind cabi_export_param(CAbiExport *e, int i);
CAbiKind cabi_export_param_elem(CAbiExport *e, int i);
CAbiCallSig *cabi_export_param_cb(CAbiExport *e, int i);
// The canonical signature text of a declared or exported function.
char *cabi_fn_sig(FnNode *fn);
// The C ABI kind of one annotation, or -1 when it has none.
int cabi_kind_ann(TypeAnn *ann, CAbiKind *elem);
void cabi_surface_manifest(CAbiSurface *s, Buf *out);
int cabi_write_header(CAbiSurface *s, const char *path);
// The same code generation for `tandem build --c-shared`: the C ABI stubs,
// the TDMCAB1 manifest, and the module's fixed entry points.
void generate_cabi_library_ir(Analyzed *a, CAbiSurface *s, Buf *out);

void analyze(Program *prog, Analyzed *out);
// The NULL-terminated host namespace names (`Math`, `fs`, `dyn`, ...): the
// ones the analyzer declares, asked for by a reader that lists names.
const char *const *builtin_host_names(void);
void generate_ir(Analyzed *a, Buf *out);
// The no-std core tier: a freestanding module with no runtime calls. Refuses
// anything that needs a tier above `tier`, naming the tier it needs.
void generate_core_ir(Analyzed *a, Buf *out, int tier);
void validate_alloc_tier(Analyzed *a);
void validate_module_tiers(Program *prog, int program_tier);
// The same code generation for `tandem build --shared`: every internal symbol
// hidden, the export wrappers and the manifest visible.
void generate_library_ir(Analyzed *a, DynSurface *d, Buf *out);
void generate_runtime_module_ir(Analyzed *a, DynSurface *d, const char *tag, Buf *out);
// Splits the program into up to `max_parts` modules that can be compiled in
// parallel and linked together. `outs` must have room for `max_parts` Bufs,
// each initialised. Returns how many were written. Emits the program once, so
// call this at most once per analysis.
int generate_ir_partitions(Analyzed *a, Buf **outs, int max_parts);

// Absolute path of the running executable. Linux reads it from /proc,
// Darwin from _NSGetExecutablePath; false when the host will not say.
bool tandem_exe_path(char *buf, size_t cap);

#endif
