// Tandem runtime: classes, instances and dynamic member access.
//
// A class is a heap object holding its field names, its static slots and its
// method table. An instance is a pointer to its class followed by one slot
// per field, base-class fields first, so a field's index is the same for
// every instance of a class and of its subclasses. Generated code reads and
// writes those slots directly when the receiver's class is known; everything
// in this file is for the dynamic case and for creating the objects.

#define _GNU_SOURCE
#include "tandem.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- lookup --------------------------------------------------------------
//
// A class is immutable once it has been built, and generated code passes one
// constant string per member name, so a (name, class) pair resolves to the
// same answer forever. Every dynamic member access is therefore answered from
// a small direct-mapped cache instead of walking the class chain comparing
// names. The cache is cleared whenever a method is added, which only happens
// while classes are being set up.

#define RES_CACHE_SIZE 256u

typedef struct {
    const char *name;  // the generated name constant, or NULL when empty
    Value cls;         // the class the lookup started from
    Value method;      // METHOD_INSTANCE, or V_UNDEF
    Value getter;      // METHOD_GETTER, or V_UNDEF
    Value setter;      // METHOD_SETTER, or V_UNDEF
    Value staticFn;    // METHOD_STATIC, or V_UNDEF
    Value staticOwner; // the class holding the static slot, or V_UNDEF
    int32_t field;     // field index, or -1
    int32_t staticIdx; // static slot index, or -1
} ResEntry;

static ResEntry res_cache[RES_CACHE_SIZE];

static void res_cache_clear(void) {
    for (uint32_t i = 0; i < RES_CACHE_SIZE; i++) res_cache[i].name = NULL;
}

static Value find_method(Value cls, const char *name, int kind) {
    for (Value c = cls; is_class(c); c = as_class(c)->parent) {
        Class *k = as_class(c);
        for (uint32_t i = 0; i < k->nmethods; i++) {
            if (k->methods[i].kind == kind && strcmp(k->methods[i].name, name) == 0)
                return k->methods[i].fn;
        }
    }
    return V_UNDEF;
}

static int find_field(Value cls, const char *name) {
    Class *k = as_class(cls);
    // Fields are stored base class first, so a shadowed name appears more than
    // once: scan from the end to find the most derived one.
    for (uint32_t i = k->nfields; i-- > 0;) {
        if (strcmp(k->fields[i], name) == 0) return (int)i;
    }
    return -1;
}

static Class *find_static(Value cls, const char *name, int *index) {
    for (Value c = cls; is_class(c); c = as_class(c)->parent) {
        Class *k = as_class(c);
        for (uint32_t i = 0; i < k->nstatics; i++) {
            if (strcmp(k->statics[i], name) == 0) {
                *index = (int)i;
                return k;
            }
        }
    }
    return NULL;
}

// Everything a (name, class) pair can resolve to, resolved once and reused.
static const ResEntry *resolve(Value cls, const char *name) {
    uint64_t h = (uint64_t)(uintptr_t)name * 0x9E3779B97F4A7C15ULL;
    h ^= (uint64_t)cls * 0xC2B2AE3D27D4EB4FULL;
    ResEntry *e = &res_cache[(h ^ (h >> 29)) & (RES_CACHE_SIZE - 1)];
    if (e->name == name && e->cls == cls) return e;

    e->name = name;
    e->cls = cls;
    e->method = find_method(cls, name, METHOD_INSTANCE);
    e->getter = find_method(cls, name, METHOD_GETTER);
    e->setter = find_method(cls, name, METHOD_SETTER);
    e->staticFn = find_method(cls, name, METHOD_STATIC);
    e->field = is_class(cls) ? find_field(cls, name) : -1;
    int index = -1;
    Class *owner = is_class(cls) ? find_static(cls, name, &index) : NULL;
    e->staticOwner = owner ? ptr_value(owner) : V_UNDEF;
    e->staticIdx = index;
    return e;
}

const char *tandem_class_name_of(Value v) {
    if (is_inst(v)) return str_view(as_class(as_inst(v)->klass)->name)->data;
    if (is_class(v)) return str_view(as_class(v)->name)->data;
    return "object";
}

static void fail_member(const char *what, const char *name, Value obj, int line,
                        int col) {
    char buf[256];
    if (is_class(obj))
        snprintf(buf, sizeof buf, "Type error: class '%s' has no %s '%s'",
                 tandem_class_name_of(obj), what, name);
    else
        snprintf(buf, sizeof buf, "Type error: class '%s' has no %s '%s'",
                 tandem_class_name_of(obj), what, name);
    tandem_panic(buf, line, col);
}

// ---- class objects -------------------------------------------------------

Value tandem_class_new(const char *name, Value parent, int nfields,
                       const char **fields, int nstatics, const char **statics) {
    Class *c = (Class *)tandem_alloc(sizeof(Class));
    memset(c, 0, sizeof *c);
    c->h.tag = T_CLASS;
    c->h.size = sizeof(Class);
    c->name = tandem_str_new(name, strlen(name));
    c->parent = is_class(parent) ? parent : V_UNDEF;

    uint32_t base = 0;
    const char **base_fields = NULL;
    if (c->parent != V_UNDEF) {
        Class *p = as_class(c->parent);
        base = p->nfields;
        base_fields = p->fields;
    }
    c->nfields = base + (uint32_t)nfields;
    if (c->nfields) {
        c->fields = (const char **)tandem_alloc(sizeof(char *) * c->nfields);
        for (uint32_t i = 0; i < base; i++) c->fields[i] = base_fields[i];
        for (int i = 0; i < nfields; i++) c->fields[base + (uint32_t)i] = fields[i];
    }

    c->nstatics = (uint32_t)nstatics;
    if (nstatics > 0) {
        c->statics = (const char **)tandem_alloc(sizeof(char *) * (size_t)nstatics);
        for (int i = 0; i < nstatics; i++) c->statics[i] = statics[i];
        c->staticValues = (Value *)tandem_alloc(sizeof(Value) * (size_t)nstatics);
        for (int i = 0; i < nstatics; i++) c->staticValues[i] = V_UNDEF;
    }

    c->ctor = V_UNDEF;
    c->fieldInit = V_UNDEF;
    return ptr_value(c);
}

void tandem_class_add_method(Value cls, const char *name, Value fn, int kind) {
    Class *c = as_class(cls);
    if (c->nmethods == c->capMethods) {
        uint32_t cap = c->capMethods ? c->capMethods * 2 : 8;
        MethodEntry *methods =
            (MethodEntry *)tandem_alloc(sizeof(MethodEntry) * (size_t)cap);
        if (c->nmethods)
            memcpy(methods, c->methods, sizeof(MethodEntry) * c->nmethods);
        c->methods = methods;
        c->capMethods = cap;
    }
    MethodEntry *m = &c->methods[c->nmethods++];
    m->name = name;
    m->fn = fn;
    m->kind = kind;
    m->pad = 0;
    res_cache_clear();
}

void tandem_class_set_ctor(Value cls, Value fn) { as_class(cls)->ctor = fn; }

void tandem_class_set_field_init(Value cls, Value fn) {
    as_class(cls)->fieldInit = fn;
}

void tandem_class_add_interface(Value cls, int id) {
    Class *c = as_class(cls);
    if (c->nifaces == c->capIfaces) {
        uint32_t cap = c->capIfaces ? c->capIfaces * 2 : 4;
        int32_t *ids = (int32_t *)tandem_alloc(sizeof(int32_t) * (size_t)cap);
        if (c->nifaces) memcpy(ids, c->ifaces, sizeof(int32_t) * c->nifaces);
        c->ifaces = ids;
        c->capIfaces = cap;
    }
    c->ifaces[c->nifaces++] = id;
}

Value tandem_class_static_get(Value cls, int index) {
    if (!is_class(cls)) tandem_panic("Type error: expected a class", 0, 0);
    Class *c = as_class(cls);
    if (index < 0 || (uint32_t)index >= c->nstatics) return V_UNDEF;
    return c->staticValues[index];
}

void tandem_class_static_set(Value cls, int index, Value v) {
    if (!is_class(cls)) tandem_panic("Type error: expected a class", 0, 0);
    Class *c = as_class(cls);
    if (index < 0 || (uint32_t)index >= c->nstatics) return;
    c->staticValues[index] = v;
}

// ---- instances -----------------------------------------------------------

Value tandem_inst_new(Value cls) {
    if (!is_class(cls))
        tandem_panic_value("Type error: expected a class but got ", cls, "", 0, 0);
    Class *c = as_class(cls);
    size_t size = tdm_inst_bytes(c->nfields);
    tandem_census_add(SITE_INST, size);
    Inst *inst = (Inst *)tandem_alloc(size);
    inst->h.tag = T_INST;
    inst->h.size = (uint32_t)size;
    inst->klass = cls;
    for (uint32_t i = 0; i < c->nfields; i++) inst->fields[i] = V_UNDEF;
    return ptr_value(inst);
}

// The overwhelmingly common case is a plain Tandem function reached with six
// or fewer arguments; everything else falls back to the general dispatch.
static inline Value call_plain(Value self, Fn *f, int argc, Value *argv) {
    return ((TandemFn)f->code)(
        self, argc, argc > 0 ? argv[0] : V_UNDEF, argc > 1 ? argv[1] : V_UNDEF,
        argc > 2 ? argv[2] : V_UNDEF, argc > 3 ? argv[3] : V_UNDEF,
        argc > 4 ? argv[4] : V_UNDEF, argc > 5 ? argv[5] : V_UNDEF);
}

static inline bool is_plain_fn(Value fn, Fn **out) {
    if (!is_ptr(fn)) return false;
    Fn *f = (Fn *)to_ptr(fn);
    if (f->h.tag != T_FN || f->flags != 0) return false;
    *out = f;
    return true;
}

Value tandem_invoke(Value self, Value fn, int argc, Value *argv, int line, int col) {
    Fn *f;
    if (is_plain_fn(fn, &f)) return call_plain(self, f, argc, argv);
    if (!is_ptr(fn))
        tandem_panic_value("Type error: ", fn, " is not a function", line, col);
    Obj *o = (Obj *)to_ptr(fn);
    if (o->tag == T_BOUND)
        return tandem_method_call(as_bound(fn)->method, as_bound(fn)->recv, argc,
                                  argv, line, col);
    if (o->tag == T_MBOUND)
        return tandem_invoke(as_mbound(fn)->recv, as_mbound(fn)->fn, argc, argv, line,
                             col);
    if (o->tag == T_PARTIAL) {
        // The bound arguments run ahead of the call's own: a sixteen-argument
        // list covers every shape a case writes without allocating.
        Partial *p = as_partial(fn);
        size_t n = (size_t)p->nfixed + (size_t)argc;
        Value stack[16];
        Value *merged = n <= 16 ? stack : (Value *)tandem_alloc(n * sizeof(Value));
        for (uint32_t i = 0; i < p->nfixed; i++) merged[i] = p->fixed[i];
        for (int i = 0; i < argc; i++) merged[p->nfixed + i] = argv[i];
        return tandem_invoke(self, p->fn, (int)n, merged, line, col);
    }
    if (o->tag != T_FN)
        tandem_panic_value("Type error: ", fn, " is not a function", line, col);
    f = (Fn *)o;
    if (f->flags & FN_GEN) return tandem_coro_newv_self(self, fn, argc, argv);
    if (f->flags & FN_ASYNC) return tandem_async_newv_self(self, fn, argc, argv);
    if (f->flags & FN_MEM) return ((TandemFnMem)f->code)(self, argc, argv);
    return call_plain(self, f, argc, argv);
}

static void run_field_init(Value self, Class *c, int line, int col) {
    if (c->fieldInit == V_UNDEF) return;
    Value argv[1] = {V_UNDEF};
    tandem_invoke(self, c->fieldInit, 0, argv, line, col);
}

// ---- the construction site -----------------------------------------------
//
// A `new` expression in generated code passes its own span here, so a class's
// constructor can name the line the object was made on even when the
// constructor runs several frames deeper (a subclass calling `super`). The
// runtime keeps a small stack of them because constructors nest.

typedef struct {
    const char *file;
    int line;
    int col;
} CtorSite;

#define TANDEM_CTOR_MAX 8

static _Thread_local CtorSite g_ctor_sites[TANDEM_CTOR_MAX];
static _Thread_local int g_ctor_depth;

static void ctor_site_push(int line, int col) {
    if (g_ctor_depth >= TANDEM_CTOR_MAX) return;
    CtorSite *s = &g_ctor_sites[g_ctor_depth++];
    s->file = tandem_here_file;
    s->line = line > 0 ? line : tandem_here_line;
    s->col = line > 0 ? col : tandem_here_col;
}

static void ctor_site_pop(void) {
    if (g_ctor_depth > 0) g_ctor_depth--;
}

// `new C(...)` when the class is not known at compile time, or when the
// arguments are spread.
Value tandem_new(Value cls, int argc, Value *argv, int line, int col) {
    Value inst = tandem_inst_new(cls);
    Class *c = as_class(cls);
    // The root class's field initialisers run first; each parent constructor
    // runs one more level's through tandem_super_call.
    Class *root = c;
    while (is_class(root->parent)) root = as_class(root->parent);
    run_field_init(inst, root, line, col);
    if (c->ctor == V_UNDEF)
        tandem_panic("Type error: this class has no constructor", line, col);
    ctor_site_push(line, col);
    tandem_invoke(inst, c->ctor, argc, argv, line, col);
    // A constructor that raised still returns through here: an exception is a
    // pending flag, not an unwind, so the site is always popped.
    ctor_site_pop();
    return inst;
}

// `super(...)` with spread arguments: the parent constructor, then this
// class's own field initialisers.
void tandem_super_call(Value self, Value parent, Value cls, int argc, Value *argv,
                       int line, int col) {
    if (!is_class(parent) || !is_class(cls))
        tandem_panic("Type error: 'super' is only allowed in a derived class", line,
                     col);
    Class *p = as_class(parent);
    if (p->ctor != V_UNDEF) tandem_invoke(self, p->ctor, argc, argv, line, col);
    run_field_init(self, as_class(cls), line, col);
}

bool tandem_instanceof(Value v, Value cls) {
    if (!is_inst(v) || !is_class(cls)) return false;
    for (Value c = as_inst(v)->klass; is_class(c); c = as_class(c)->parent) {
        if (c == cls) return true;
    }
    return false;
}

// ---- dynamic member access -----------------------------------------------

static Value mbound_new(Value recv, Value fn) {
    MBound *b = (MBound *)tandem_alloc(sizeof(MBound));
    b->h.tag = T_MBOUND;
    b->h.size = sizeof(MBound);
    b->recv = recv;
    b->fn = fn;
    return ptr_value(b);
}

// ---- the own-property methods every value answers ------------------------
//
// `hasOwnProperty` and `propertyIsEnumerable` ask about a value's own fields,
// which is a question this runtime can answer without a prototype chain: there
// is no inherited field to confuse with an own one, and a class's methods are
// not own fields of its instances. They are looked up only after a member read
// or a call has already missed, so an object carries no extra field and pays
// nothing until a program asks for one of these names.
//
// `isPrototypeOf` is deliberately absent and is not a gap: it needs a prototype
// object to name as its receiver (`Parent.prototype.isPrototypeOf(x)`), this
// language has no such value, and answering `false` for every pair would be a
// wrong value rather than a missing name.

static Value own_bound(Value recv, void *code) {
    return mbound_new(recv, tandem_closure_new(code, 1, FN_BUILTIN, 0, 1, 1));
}

// A string key against an object map or an instance's declared fields, and an
// index or `length` against an array or a string.
static bool own_holds(Value v, Value key) {
    const char *k = str_view(tandem_str_from_value(key))->data;
    if (is_objmap(v)) return tandem_objmap_has(v, k);
    if (is_inst(v)) return resolve(as_inst(v)->klass, k)->field >= 0;
    if (is_arr(v) || is_str(v)) {
        if (strcmp(k, "length") == 0) return true;
        if (*k == '\0') return false;
        char *end = NULL;
        double d = strtod(k, &end);
        if (!end || *end != '\0' || d < 0 || d != (double)(long)d) return false;
        double len = is_arr(v) ? (double)as_arr(v)->len : tandem_str_cp_length(v);
        return d < len;
    }
    return false;
}

// Every field of an object map or an instance is enumerable; an array's and a
// string's `length` is not, which is the one false answer the runtime already
// gives -- the same one Object.getOwnPropertyDescriptor reports for it.
static bool own_is_enumerable(Value v, Value key) {
    const char *k = str_view(tandem_str_from_value(key))->data;
    if ((is_arr(v) || is_str(v)) && strcmp(k, "length") == 0) return false;
    return own_holds(v, key);
}

static Value own_has_own_property(Value self, int argc, Value a0, Value a1,
                                  Value a2, Value a3, Value a4, Value a5) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return own_holds(self, a0) ? V_TRUE : V_FALSE;
}

static Value own_property_is_enumerable(Value self, int argc, Value a0, Value a1,
                                        Value a2, Value a3, Value a4, Value a5) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    if (!own_holds(self, a0)) return V_FALSE;
    return own_is_enumerable(self, a0) ? V_TRUE : V_FALSE;
}

// The method one of those names asks for, bound to `recv`, or V_UNDEF when the
// name is not one of them. Callers ask this only after their own lookup missed.
// The three array iterator methods each answer the walk the loop already uses,
// differing only in what a step produces: the element, the index, or the pair.
static Value arr_values_method(Value self, int argc, Value a0, Value a1,
                               Value a2, Value a3, Value a4, Value a5) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return tandem_iter_over_array(self, 0);
}

static Value arr_keys_method(Value self, int argc, Value a0, Value a1, Value a2,
                             Value a3, Value a4, Value a5) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return tandem_iter_over_array(self, 3);
}

static Value arr_entries_method(Value self, int argc, Value a0, Value a1,
                                Value a2, Value a3, Value a4, Value a5) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return tandem_iter_over_array(self, 4);
}

static Value iter_next_method(Value self, int argc, Value a0, Value a1, Value a2,
                              Value a3, Value a4, Value a5) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return tandem_iter_result_next(self);
}

Value tandem_own_method(Value recv, const char *name) {
    if (strcmp(name, "hasOwnProperty") == 0)
        return own_bound(recv, (void *)own_has_own_property);
    if (strcmp(name, "propertyIsEnumerable") == 0)
        return own_bound(recv, (void *)own_property_is_enumerable);
    if (is_arr(recv) && strcmp(name, "values") == 0)
        return own_bound(recv, (void *)arr_values_method);
    if (is_arr(recv) && strcmp(name, "keys") == 0)
        return own_bound(recv, (void *)arr_keys_method);
    if (is_arr(recv) && strcmp(name, "entries") == 0)
        return own_bound(recv, (void *)arr_entries_method);
    if (tandem_iter_is_value(recv) && strcmp(name, "next") == 0)
        return own_bound(recv, (void *)iter_next_method);
    return V_UNDEF;
}

// The closure a method was defined as. A method's `self` is its receiver (the
// instance, or the class for statics), so the captured cells cannot be read
// from it; they live in the method closure stored in the class's table. This
// is only called by the prologue of methods that actually capture something.
Value tandem_method_closure(Value self, const char *name) {
    Value cls = is_inst(self) ? as_inst(self)->klass : self;
    if (!is_class(cls)) return V_UNDEF;
    for (Value c = cls; is_class(c); c = as_class(c)->parent) {
        Class *k = as_class(c);
        for (uint32_t i = 0; i < k->nmethods; i++) {
            if (strcmp(k->methods[i].name, name) == 0) return k->methods[i].fn;
        }
    }
    // Constructors and field initialisers are not in the method table.
    for (Value c = cls; is_class(c); c = as_class(c)->parent) {
        Class *k = as_class(c);
        if (strcmp(name, "constructor") == 0 && k->ctor != V_UNDEF) return k->ctor;
        if (strcmp(name, "__fieldinit") == 0 && k->fieldInit != V_UNDEF)
            return k->fieldInit;
    }
    return V_UNDEF;
}

Value tandem_obj_get(Value obj, const char *name, int line, int col) {
    if (is_inst(obj)) {
        Inst *inst = as_inst(obj);
        const ResEntry *r = resolve(inst->klass, name);
        if (r->getter != V_UNDEF) {
            Value argv[1] = {V_UNDEF};
            return tandem_invoke(obj, r->getter, 0, argv, line, col);
        }
        if (r->field >= 0) return inst->fields[r->field];
        if (r->method != V_UNDEF) return mbound_new(obj, r->method);
        Value own = tandem_own_method(obj, name);
        if (own != V_UNDEF) return own;
        fail_member("property", name, obj, line, col);
        return V_UNDEF;
    }
    if (is_class(obj)) {
        const ResEntry *r = resolve(obj, name);
        if (r->staticOwner != V_UNDEF)
            return as_class(r->staticOwner)->staticValues[r->staticIdx];
        if (r->staticFn != V_UNDEF) return mbound_new(obj, r->staticFn);
        fail_member("static member", name, obj, line, col);
        return V_UNDEF;
    }
    return tandem_member_get(obj, name, line, col);
}

// Like tandem_obj_get, but an absent member is undefined instead of an error:
// optional interface members need not exist on the implementing class.
Value tandem_obj_get_optional(Value obj, const char *name, int line, int col) {
    if (is_inst(obj)) {
        Inst *inst = as_inst(obj);
        const ResEntry *r = resolve(inst->klass, name);
        if (r->getter != V_UNDEF) {
            Value argv[1] = {V_UNDEF};
            return tandem_invoke(obj, r->getter, 0, argv, line, col);
        }
        if (r->field >= 0) return inst->fields[r->field];
        if (r->method != V_UNDEF) return mbound_new(obj, r->method);
        return tandem_own_method(obj, name);
    }
    if (is_class(obj)) {
        const ResEntry *r = resolve(obj, name);
        if (r->staticOwner != V_UNDEF)
            return as_class(r->staticOwner)->staticValues[r->staticIdx];
        if (r->staticFn != V_UNDEF) return mbound_new(obj, r->staticFn);
        return V_UNDEF;
    }
    return tandem_member_get(obj, name, line, col);
}

// Does an instance or class have this field/method/static, without invoking a
// getter? This is the `in` check.
bool tandem_obj_has(Value obj, const char *name) {
    if (is_inst(obj)) {
        const ResEntry *r = resolve(as_inst(obj)->klass, name);
        return r->getter != V_UNDEF || r->field >= 0 || r->method != V_UNDEF;
    }
    if (is_class(obj)) {
        const ResEntry *r = resolve(obj, name);
        return r->staticOwner != V_UNDEF || r->staticFn != V_UNDEF;
    }
    return false;
}

void tandem_obj_set(Value obj, const char *name, Value v, int line, int col) {
    if (is_inst(obj)) {
        Inst *inst = as_inst(obj);
        const ResEntry *r = resolve(inst->klass, name);
        if (r->setter != V_UNDEF) {
            Value argv[1] = {v};
            tandem_invoke(obj, r->setter, 1, argv, line, col);
            return;
        }
        if (r->field >= 0) {
            inst->fields[r->field] = v;
            return;
        }
        fail_member("writable property", name, obj, line, col);
        return;
    }
    if (is_class(obj)) {
        const ResEntry *r = resolve(obj, name);
        if (r->staticOwner != V_UNDEF) {
            as_class(r->staticOwner)->staticValues[r->staticIdx] = v;
            return;
        }
        fail_member("static member", name, obj, line, col);
        return;
    }
    tandem_member_set(obj, name, v, line, col);
}

Value tandem_obj_call(Value obj, const char *name, int argc, Value *argv, int line,
                      int col) {
    if (is_ptr(obj) && ((Obj *)to_ptr(obj))->tag == T_INST) {
        Inst *inst = as_inst(obj);
        const ResEntry *r = resolve(inst->klass, name);
        Fn *f;
        if (is_plain_fn(r->method, &f)) return call_plain(obj, f, argc, argv);
        if (r->method != V_UNDEF)
            return tandem_invoke(obj, r->method, argc, argv, line, col);
        if (r->field >= 0) return tandem_call(inst->fields[r->field], argc, argv, line, col);
        Value own = tandem_own_method(obj, name);
        if (own != V_UNDEF) return tandem_call(own, argc, argv, line, col);
        fail_member("method", name, obj, line, col);
        return V_UNDEF;
    }
    if (is_class(obj)) {
        const ResEntry *r = resolve(obj, name);
        if (r->staticFn != V_UNDEF)
            return tandem_invoke(obj, r->staticFn, argc, argv, line, col);
        if (r->staticOwner != V_UNDEF)
            return tandem_call(as_class(r->staticOwner)->staticValues[r->staticIdx],
                               argc, argv, line, col);
        fail_member("static method", name, obj, line, col);
        return V_UNDEF;
    }
    if (is_objmap(obj)) {
        if (!tandem_objmap_has(obj, name)) {
            Value own = tandem_own_method(obj, name);
            if (own != V_UNDEF) return tandem_call(own, argc, argv, line, col);
        }
        Value fn = tandem_objmap_get(obj, name, line, col);
        return tandem_call(fn, argc, argv, line, col);
    }
    Value own = tandem_own_method(obj, name);
    if (own != V_UNDEF) return tandem_call(own, argc, argv, line, col);
    int id = tandem_method_id(obj, name);
    if (id) return tandem_method_call((uint32_t)id, obj, argc, argv, line, col);
    char buf[256];
    snprintf(buf, sizeof buf, "Type error: %s has no method '%s'",
             tandem_value_type_name(obj), name);
    tandem_panic(buf, line, col);
    return V_UNDEF;
}

// A class declares itself walkable with a member called `iterate`, which
// answers something the runtime can walk. There is no Symbol here, so the name
// is the whole protocol. Declaring is a lookup, not a call: the iterable
// question is asked more than once per loop and a method with side effects must
// not run twice.
bool tandem_obj_declares_iterate(Value v) {
    if (!is_inst(v)) return false;
    return resolve(as_inst(v)->klass, "iterate")->method != V_UNDEF;
}

Value tandem_obj_iterate(Value v, int line, int col) {
    return tandem_obj_call(v, "iterate", 0, NULL, line, col);
}

Value tandem_obj_call_cached(Value obj, const char *name, int argc, Value *argv,
                             int line, int col, Value *cache_cls, Value *cache_fn) {
    if (is_ptr(obj) && ((Obj *)to_ptr(obj))->tag == T_INST) {
        Inst *inst = as_inst(obj);
        const ResEntry *r = resolve(inst->klass, name);
        if (r->method != V_UNDEF) {
            *cache_cls = inst->klass;
            *cache_fn = r->method;
            return tandem_invoke(obj, r->method, argc, argv, line, col);
        }
    }
    return tandem_obj_call(obj, name, argc, argv, line, col);
}

Value tandem_obj_bound(Value obj, const char *name) {
    Value method = is_inst(obj) ? resolve(as_inst(obj)->klass, name)->method
                                : resolve(obj, name)->staticFn;
    if (method == V_UNDEF) {
        fail_member("method", name, obj, 0, 0);
        return V_UNDEF;
    }
    return mbound_new(obj, method);
}

Value tandem_obj_method(Value obj, const char *name) {
    Value method = is_inst(obj) ? resolve(as_inst(obj)->klass, name)->method
                                : resolve(obj, name)->staticFn;
    if (method == V_UNDEF) {
        fail_member("method", name, obj, 0, 0);
        return V_UNDEF;
    }
    return method;
}

// ---- printing ------------------------------------------------------------

void tandem_format_instance(Value v, char **out, size_t *len, size_t *cap,
                            bool quoted_strings) {
    Inst *inst = as_inst(v);
    Class *c = as_class(inst->klass);
    tandem_buf_str(out, len, cap, str_view(c->name)->data);
    tandem_buf_str(out, len, cap, " {");
    for (uint32_t i = 0; i < c->nfields; i++) {
        tandem_buf_str(out, len, cap, i ? ", " : " ");
        tandem_buf_str(out, len, cap, c->fields[i]);
        tandem_buf_str(out, len, cap, ": ");
        tandem_format(inst->fields[i], out, len, cap, quoted_strings);
    }
    tandem_buf_str(out, len, cap, c->nfields ? " }" : "}");
}

void tandem_format_class(Value v, char **out, size_t *len, size_t *cap) {
    tandem_buf_str(out, len, cap, "[class ");
    tandem_buf_str(out, len, cap, str_view(as_class(v)->name)->data);
    tandem_buf_str(out, len, cap, "]");
}

// The toString an instance answers String() with, or V_UNDEF when its class
// does not define one.
Value tandem_inst_tostring_method(Value v) {
    Inst *inst = as_inst(v);
    return resolve(inst->klass, "toString")->method;
}

// ---- plain object maps ---------------------------------------------------
// Object literals and JSON.parse produce these: an insertion-ordered,
// string-keyed map. Like everything else in the runtime they live in the
// arena, so the storage is allocated, never freed.

Value tandem_objmap_new(void) {
    stat_objmaps++;
    tandem_census_add(SITE_OBJMAP, sizeof(ObjMap));
    ObjMap *o = (ObjMap *)tandem_alloc(sizeof(ObjMap));
    o->h.tag = T_OBJMAP;
    o->h.size = sizeof(ObjMap);
    o->len = 0;
    o->cap = 0;
    o->keys = NULL;
    o->vals = NULL;
    o->tags = NULL;
    o->slots = NULL;
    o->slot_cap = 0;
    return ptr_value(o);
}

// A key's word: its first eight bytes, low byte first, stopping at the end of
// the key. A lookup compares these before it touches the strings, so an entry
// that cannot be the one asked for costs a load and a compare instead of a
// strcmp call. For a key of eight bytes or fewer the packing is injective, and a
// matching word is confirmed against the bytes anyway, so a longer key that
// shares a prefix can never return the wrong slot.
//
// The primitives take a length because a key that came out of a document is a
// span of bytes rather than a C string, and it is deliberately never made into
// one: the parser used to build a Str for every key and throw it away, 360,000
// blocks on the json-parse row, because the map hashes and copies those bytes
// anyway.
static uint64_t key_tag_n(const char *key, size_t len) {
    uint64_t tag = 0;
    for (size_t i = 0; i < 8 && i < len; i++) tag |= (uint64_t)(unsigned char)key[i] << (8 * i);
    return tag;
}

static uint64_t objmap_hash_n(const char *key, size_t len) {
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)(unsigned char)key[i];
        h *= 1099511628211ULL;
    }
    return h;
}

// A stored key is NUL-terminated, so a span matches it when the lengths agree and
// the bytes do. Comparing the length first keeps memcmp from reading past a
// shorter stored key.
static bool key_is_span(const char *stored, const char *key, size_t len) {
    return strlen(stored) == len && memcmp(stored, key, len) == 0;
}

static uint64_t key_tag(const char *key) { return key_tag_n(key, strlen(key)); }

// The hash a key is filed under. FNV-1a over the whole key, because the
// eight-byte tag is only a cheap pre-filter inside a probe: two keys that share
// their first eight bytes must still land where their full text says.
static uint64_t objmap_hash(const char *key) { return objmap_hash_n(key, strlen(key)); }

// One copy of each key, shared by every map that takes it. A document of n
// objects with three members each answers the same three keys 3n times, and
// before this each one was a fresh block: 360,001 of them in the json-parse row.
// The copies live outside the collector on purpose. A block in the arena is
// swept once nothing marks it, and a shared key has to outlive whichever map the
// collector frees first, so an interned key is malloc'd and owned by this table
// for the life of the process. The table is bounded and never cleared, which is
// also the bound on that memory: at most INTERN_SLOTS keys are ever interned.
//
// A slot is only ever filled, never replaced or evicted, so a key that a map
// holds can never be handed back to the allocator or reused for another key --
// that is the one way sharing could become observable, and the table cannot do
// it. When it reaches INTERN_LIMIT it stops taking new keys and the caller takes
// its own copy, which is the per-map allocation this had before; keys already in
// the table keep being found, so the limit costs a short probe rather than the
// whole win.
#define INTERN_SLOTS 1024
// Three quarters full at most: a miss then walks a short cluster instead of the
// whole table, which is what makes "stop interning" cheap rather than a cliff.
#define INTERN_LIMIT (INTERN_SLOTS * 3 / 4)
static char *intern_keys[INTERN_SLOTS];
static uint64_t intern_hashes[INTERN_SLOTS];
static uint32_t intern_used;

static char *intern_key_n(const char *key, size_t len) {
    uint64_t h = objmap_hash_n(key, len);
    uint32_t mask = INTERN_SLOTS - 1;
    uint32_t at = (uint32_t)h & mask;
    for (uint32_t probes = 0; probes < INTERN_SLOTS; probes++) {
        char *slot = intern_keys[at];
        if (!slot) {
            if (intern_used == INTERN_LIMIT) return NULL;
            char *owned = (char *)malloc(len + 1);
            if (!owned) return NULL;
            memcpy(owned, key, len);
            owned[len] = 0;
            intern_keys[at] = owned;
            intern_hashes[at] = h;
            intern_used++;
            return owned;
        }
        if (intern_hashes[at] == h && key_is_span(slot, key, len)) return slot;
        at = (at + 1) & mask;
    }
    return NULL;
}

static char *intern_key(const char *key) { return intern_key_n(key, strlen(key)); }

// Below the index threshold a map is a short list and a scan beats a hash: the
// entries carry key_tag(), so a probe compares one word before any strcmp, and
// the hash the index would probe with is not computed at all. The threshold is
// measured, not chosen. On objects of n keys read back one key at a time (200k
// objects, three reps, one session on one tree), with `v` the threshold and a
// threshold of n meaning a map of n keys still scans:
//
//   24-key row: v=24 (scan)     16,209,869,019   v=8 (index at 9) 16,516,892,339
//   32-key row: v=24 (index at 25) 21,011,600,568  v=32 (scan)    21,042,470,657
//
// So a scan wins by 1.86% at 24 keys, and at 32 keys indexing from the 25th wins
// by 0.147%: the crossing is between 24 and 32, and 24 is the largest value
// measured to win. A map of 24 members scans; one of 25 indexes at 25. The
// benchmark rows carry three keys and two fields, far below it.
#ifndef OBJMAP_LINEAR
#define OBJMAP_LINEAR 24
#endif

static void objmap_index_refill(ObjMap *o) {
    if (!o->slots) return;
    memset(o->slots, 0xff, sizeof(int32_t) * o->slot_cap);
    uint32_t mask = o->slot_cap - 1;
    for (uint32_t i = 0; i < o->len; i++) {
        uint32_t at = (uint32_t)objmap_hash(o->keys[i]) & mask;
        while (o->slots[at] >= 0) at = (at + 1) & mask;
        o->slots[at] = (int32_t)i;
    }
}

static void objmap_index_reserve(ObjMap *o, uint32_t want) {
    // The first OBJMAP_LINEAR entries need no index at all, which is where a
    // plain object from a literal or a parsed document lives its whole life.
    if (!o->slots && want <= OBJMAP_LINEAR) return;
    uint32_t cap = o->slot_cap ? o->slot_cap : 8;
    // Two thirds full at most, so a probe that misses reaches an empty slot.
    while ((uint64_t)want * 3 > (uint64_t)cap * 2) cap *= 2;
    if (cap == o->slot_cap) return;
    tandem_census_add(SITE_OBJMAP_ARRAY, sizeof(int32_t) * cap);
    o->slots = (int32_t *)tandem_alloc(sizeof(int32_t) * cap);
    memset(o->slots, 0xff, sizeof(int32_t) * cap);
    o->slot_cap = cap;
    objmap_index_refill(o);
}

static int objmap_find_tagged_n(const ObjMap *o, uint64_t tag, const char *key, size_t len) {
    if (!o->slots) {
        for (uint32_t i = 0; i < o->len; i++) {
            if (o->tags[i] == tag && key_is_span(o->keys[i], key, len)) return (int)i;
        }
        return -1;
    }
    uint32_t mask = o->slot_cap - 1;
    uint32_t at = (uint32_t)objmap_hash_n(key, len) & mask;
    for (;;) {
        int32_t pos = o->slots[at];
        if (pos < 0) return -1;
        if (o->tags[pos] == tag && key_is_span(o->keys[pos], key, len)) return (int)pos;
        at = (at + 1) & mask;
    }
}

static int objmap_find_tagged(const ObjMap *o, uint64_t tag, const char *key) {
    return objmap_find_tagged_n(o, tag, key, strlen(key));
}

static int objmap_find(const ObjMap *o, const char *key) {
    return objmap_find_tagged(o, key_tag(key), key);
}

bool tandem_objmap_has(Value obj, const char *key) {
    return is_objmap(obj) && objmap_find((ObjMap *)to_ptr(obj), key) >= 0;
}

void tandem_objmap_set(Value obj, const char *key, Value v) {
    tandem_objmap_set_bytes(obj, key, strlen(key), v);
}

// The same insertion, with the key as the span of bytes it already is. This is
// the one a parser calls: a key from a document is a range of the document, and
// copying it into a Str first only to have this function copy it again was half
// the parse side's allocation. Everything the caller can observe is unchanged --
// the stored key is still one NUL-terminated copy, shared through the intern
// table -- because the length is only how the bytes are found, never how they are
// kept.
void tandem_objmap_set_bytes(Value obj, const char *key, size_t len, Value v) {
    ObjMap *o = (ObjMap *)to_ptr(obj);
    uint64_t tag = key_tag_n(key, len);
    int at = objmap_find_tagged_n(o, tag, key, len);
    if (at >= 0) {
        o->vals[at] = v;
        return;
    }
    if (o->len == o->cap) {
        uint32_t cap = o->cap ? o->cap * 2 : 4;
        // The three entry arrays stay three blocks on purpose. The collector
        // walks a block's words and resolves each word that lands inside the
        // arena to the block that holds it; `vals` and `tags` pointing into the
        // middle of a shared block is an interior pointer it cannot resolve, and
        // a map built that way crashed on the first collection. One block saved
        // is not worth a collector that has to know about interiors.
        tandem_census_add(SITE_OBJMAP_ARRAY, sizeof(char *) * cap + sizeof(Value) * cap +
                                              sizeof(uint64_t) * cap);
        char **keys = (char **)tandem_alloc(sizeof(char *) * cap);
        Value *vals = (Value *)tandem_alloc(sizeof(Value) * cap);
        uint64_t *tags = (uint64_t *)tandem_alloc(sizeof(uint64_t) * cap);
        for (uint32_t i = 0; i < o->len; i++) {
            keys[i] = o->keys[i];
            vals[i] = o->vals[i];
            tags[i] = o->tags[i];
        }
        o->keys = keys;
        o->vals = vals;
        o->tags = tags;
        o->cap = cap;
    }
    char *copy = intern_key_n(key, len);
    if (!copy) {
        size_t n = len + 1;
        tandem_census_add(SITE_MAP, n);
        copy = (char *)tandem_alloc(n);
        memcpy(copy, key, len);
        copy[len] = 0;
    }
    objmap_index_reserve(o, o->len + 1);
    if (o->slots) {
        uint32_t mask = o->slot_cap - 1;
        uint32_t slot = (uint32_t)objmap_hash_n(key, len) & mask;
        while (o->slots[slot] >= 0) slot = (slot + 1) & mask;
        o->slots[slot] = (int32_t)o->len;
    }
    o->keys[o->len] = copy;
    o->vals[o->len] = v;
    o->tags[o->len] = tag;
    o->len++;
}

Value tandem_objmap_get(Value obj, const char *key, int line, int col) {
    ObjMap *o = (ObjMap *)to_ptr(obj);
    int at = objmap_find(o, key);
    // A missing key reads as undefined, like a JavaScript object property.
    // Use the `in` operator when presence itself matters.
    if (at < 0) return V_UNDEF;
    return o->vals[at];
}

// `delete obj.key`: the entry is removed, so `key in obj` becomes false and
// the insertion order of the remaining keys is preserved.
bool tandem_objmap_delete(Value obj, const char *key) {
    if (!is_objmap(obj)) return false;
    ObjMap *o = (ObjMap *)to_ptr(obj);
    int at = objmap_find(o, key);
    if (at < 0) return false;
    for (uint32_t i = (uint32_t)at; i + 1 < o->len; i++) {
        o->keys[i] = o->keys[i + 1];
        o->vals[i] = o->vals[i + 1];
        o->tags[i] = o->tags[i + 1];
    }
    o->len--;
    objmap_index_refill(o);
    return true;
}

// `{ ...source }`: copies every own enumerable property of an object map or
// the fields of a class instance onto `target`, a later key winning.
void tandem_objmap_spread(Value target, Value source, int line, int col) {
    if (!is_objmap(target))
        tandem_panic("Type error: object spread target is not an object", line, col);
    if (source == V_NULL || source == V_UNDEF) return; // spreading nullish is a no-op
    if (is_objmap(source)) {
        ObjMap *o = (ObjMap *)to_ptr(source);
        for (uint32_t i = 0; i < o->len; i++)
            tandem_objmap_set(target, o->keys[i], o->vals[i]);
        return;
    }
    if (is_inst(source)) {
        Inst *inst = as_inst(source);
        Class *c = as_class(inst->klass);
        for (uint32_t i = 0; i < c->nfields; i++)
            tandem_objmap_set(target, c->fields[i], inst->fields[i]);
        return;
    }
    tandem_panic_value("Type error: cannot spread ", source, " into an object",
                       line, col);
}

// Like JavaScript, deleting something that is not there still succeeds: the
// postcondition is that the property is gone, not that it existed.
Value tandem_delete_member(Value obj, const char *name, int line, int col) {
    if (is_objmap(obj)) {
        tandem_objmap_delete(obj, name);
        return V_TRUE;
    }
    if (is_inst(obj)) {
        Inst *inst = as_inst(obj);
        int field = find_field(inst->klass, name);
        if (field >= 0) inst->fields[field] = V_UNDEF;
        return V_TRUE;
    }
    if (is_class(obj)) {
        int index = -1;
        Class *owner = find_static(obj, name, &index);
        if (owner) owner->staticValues[index] = V_UNDEF;
        return V_TRUE;
    }
    tandem_panic_value("Type error: cannot delete a property of ", obj, "", line,
                       col);
    return V_FALSE;
}

// ---- Map and Set ---------------------------------------------------------
//
// Both are ordinary class instances with one hidden field holding a TMap.
// Their methods are native closures registered in the class's method table,
// so member lookup, binding and calls go through the same machinery as any
// user class. A Map stores key/value pairs; a Set stores its values as both.

Value tandem_Map_class = 0;
Value tandem_Set_class = 0;

static TMap *tmap_new(void) {
    TMap *m = (TMap *)tandem_alloc(sizeof(TMap));
    m->h.tag = T_MAP;
    m->h.size = sizeof(TMap);
    m->len = 0;
    m->cap = 0;
    m->keys = NULL;
    m->vals = NULL;
    m->slots = NULL;
    m->slot_cap = 0;
    return m;
}

// The hash a key is filed under. It has to agree with tmap_key_eq, so numbers
// hash by value (-0 and 0 are one key, and every NaN is one key whatever its
// payload) and strings by their bytes; everything else hashes by identity, which
// is what the comparison does.
static uint64_t tmap_hash_bytes(const char *data, uint32_t len) {
    uint64_t h = 1469598103934665603ULL;
    for (uint32_t i = 0; i < len; i++) {
        h ^= (uint64_t)(unsigned char)data[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t tmap_hash(Value v) {
    uint64_t t = v >> 48;
    if (t - 0x7FF9 > 3) {
        double d = to_double(v);
        if (d == 0) d = 0.0;
        // A NaN key has to hash the same on the way in and on the way out, and
        // the bit pattern of a NaN is not one pattern: two NaNs that differ in
        // their bits would land in different slots and never meet. One canonical
        // quiet NaN, mixed the same way as any other value.
        uint64_t bits;
        if (d != d) {
            bits = 0x7ff8000000000000ULL;
        } else {
            memcpy(&bits, &d, sizeof bits);
        }
        bits ^= bits >> 33;
        bits *= 0xff51afd7ed558ccdULL;
        bits ^= bits >> 33;
        return bits;
    }
    if (t == SSTR_TAG || t == SSTR_TAG6) {
        char buf[8];
        uint32_t n = sstr_put_bytes(v, buf);
        return tmap_hash_bytes(buf, n);
    }
    if (t == 0x7FFA && ((Obj *)to_ptr(v))->tag == T_STR) {
        Str *s = (Str *)to_ptr(v);
        return tmap_hash_bytes(s->data, s->len);
    }
    // Two equal words are equal keys, so they hash by their bits rather than
    // by which WordBox happens to carry them.
    if (t == 0x7FFA && ((Obj *)to_ptr(v))->tag == T_WORD) {
        uint64_t bits = ((WordBox *)to_ptr(v))->bits;
        bits ^= bits >> 33;
        bits *= 0xff51afd7ed558ccdULL;
        bits ^= bits >> 33;
        return bits;
    }
    uint64_t h = (uint64_t)v;
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    return h;
}

// The half of the hash a slot keeps, so a probe can reject a key it did not
// come for without reading keys[]: that read is a second random access, and at
// a million entries neither array is in cache.
static inline uint32_t tmap_tag(uint64_t h) { return (uint32_t)(h >> 32); }

// Refills the index at its current size. Used after a delete shifts entries
// down, where every position past the hole has moved by one.
static void tmap_index_refill(TMap *m) {
    if (!m->slots) return;
    memset(m->slots, 0xff, sizeof(TMapSlot) * m->slot_cap);
    uint32_t mask = m->slot_cap - 1;
    for (uint32_t i = 0; i < m->len; i++) {
        uint64_t h = tmap_hash(m->keys[i]);
        uint32_t at = (uint32_t)h & mask;
        while (m->slots[at].at >= 0) at = (at + 1) & mask;
        m->slots[at].at = (int32_t)i;
        m->slots[at].tag = tmap_tag(h);
    }
}

static void tmap_index_reserve(TMap *m, uint32_t want) {
    uint32_t cap = m->slot_cap ? m->slot_cap : 8;
    // Keep the table at or below two thirds full, so a probe always reaches an
    // empty slot and a lookup that misses terminates.
    while ((uint64_t)want * 3 > (uint64_t)cap * 2) cap *= 2;
    if (cap == m->slot_cap) return;
    m->slots = (TMapSlot *)tandem_alloc(sizeof(TMapSlot) * cap);
    tandem_gc_block_is_atom(m->slots);
    memset(m->slots, 0xff, sizeof(TMapSlot) * cap);
    m->slot_cap = cap;
    tmap_index_refill(m);
}

// The key rule, which is SameValueZero: NaN is equal to itself and -0 to 0,
// and everything else keeps strict equality. With `===` a NaN key could be
// stored and never read again, which is a value lost silently rather than a
// lookup refused.
static bool tmap_key_eq(Value a, Value b) {
    if (is_num(a) && is_num(b)) {
        double x = to_double(a), y = to_double(b);
        if (x != x && y != y) return true;
        return x == y;
    }
    return tandem_strict_eq(a, b);
}

// The position `key` is filed under, or -1. `h` is the key's hash, computed by
// the caller so that a put does not pay for it twice.
// Two keys that hash to the same tag, compared where they stand: a string key
// is the common one, and `tmap_key_eq` sends it through `tandem_strict_eq` and
// `tandem_str_eq` -- two calls across a translation unit, so the probe paid a
// prologue for a length compare. The bits compare catches the same string
// object and two equal doubles; the numeric fallback keeps -0/0 and NaN.
static inline bool tmap_same_key(Value stored, Value key) {
    if (stored == key) return true;
    if (is_str(stored) && is_str(key)) {
        char xb[8], yb[8];
        uint32_t xn = str_val_len(stored), yn = str_val_len(key);
        if (xn != yn) return false;
        const char *xd = str_val_bytes(stored, xb);
        const char *yd = str_val_bytes(key, yb);
        return memcmp(xd, yd, xn) == 0;
    }
    return tmap_key_eq(stored, key);
}

static int tmap_find_hash(const TMap *m, Value key, uint64_t h) {
    if (!m->slots) return -1;
    uint32_t mask = m->slot_cap - 1;
    uint32_t tag = tmap_tag(h);
    uint32_t at = (uint32_t)h & mask;
    for (;;) {
        TMapSlot slot = m->slots[at];
        if (slot.at < 0) return -1;
        if (slot.tag == tag && tmap_key_eq(m->keys[slot.at], key)) return (int)slot.at;
        at = (at + 1) & mask;
    }
}

// The lookup a read takes. It is the same probe as `tmap_find_hash` with the
// string compare inlined: a table read is the case where that compare is paid
// on every hit, and a write can keep the smaller code path.
static int tmap_find_hash_read(const TMap *m, Value key, uint64_t h) {
    if (!m->slots) return -1;
    uint32_t mask = m->slot_cap - 1;
    uint32_t tag = tmap_tag(h);
    uint32_t at = (uint32_t)h & mask;
    for (;;) {
        TMapSlot slot = m->slots[at];
        if (slot.at < 0) return -1;
        if (slot.tag == tag && tmap_same_key(m->keys[slot.at], key)) return (int)slot.at;
        at = (at + 1) & mask;
    }
}

static int tmap_find(const TMap *m, Value key) {
    return tmap_find_hash_read(m, key, tmap_hash(key));
}

// A string key held in a caller's buffer: the lookup half of `"k" + 1` does not
// allocate a Str it will throw away, and compares the bytes against the stored
// string keys directly.
static int tmap_find_hash_bytes(const TMap *m, const char *data, uint32_t len,
                                uint64_t h) {
    if (!m->slots) return -1;
    uint32_t mask = m->slot_cap - 1;
    uint32_t tag = tmap_tag(h);
    uint32_t at = (uint32_t)h & mask;
    for (;;) {
        TMapSlot slot = m->slots[at];
        if (slot.at < 0) return -1;
        if (slot.tag == tag) {
            Value stored = m->keys[slot.at];
            if (is_str(stored)) {
                char buf[8];
                if (str_val_len(stored) == len &&
                    memcmp(str_val_bytes(stored, buf), data, len) == 0)
                    return (int)slot.at;
            }
        }
        at = (at + 1) & mask;
    }
}

static uint64_t tmap_hash_num_value(Value v) {
    double d = to_double(v);
    if (d == 0) d = 0.0;
    uint64_t bits;
    if (d != d) {
        bits = 0x7ff8000000000000ULL;
    } else {
        memcpy(&bits, &d, sizeof bits);
    }
    bits ^= bits >> 33;
    bits *= 0xff51afd7ed558ccdULL;
    bits ^= bits >> 33;
    return bits;
}

static void tmap_reserve(TMap *m, uint32_t want) {
    if (want <= m->cap) return;
    uint32_t cap = m->cap ? m->cap : 4;
    while (cap < want) cap *= 2;
    Value *keys = (Value *)tandem_alloc(sizeof(Value) * cap);
    Value *vals = (Value *)tandem_alloc(sizeof(Value) * cap);
    for (uint32_t i = 0; i < m->len; i++) {
        keys[i] = m->keys[i];
        vals[i] = m->vals[i];
    }
    m->keys = keys;
    m->vals = vals;
    m->cap = cap;
}

static void tmap_put_hash(TMap *m, Value key, Value val, uint64_t h) {
    int at = tmap_find_hash(m, key, h);
    if (at >= 0) {
        m->vals[at] = val;
        return;
    }
    tmap_reserve(m, m->len + 1);
    tmap_index_reserve(m, m->len + 1);
    uint32_t mask = m->slot_cap - 1;
    uint32_t slot = (uint32_t)h & mask;
    while (m->slots[slot].at >= 0) slot = (slot + 1) & mask;
    m->slots[slot].at = (int32_t)m->len;
    m->slots[slot].tag = tmap_tag(h);
    m->keys[m->len] = key;
    m->vals[m->len] = val;
    m->len++;
}

static void tmap_put(TMap *m, Value key, Value val) {
    tmap_put_hash(m, key, val, tmap_hash(key));
}

static bool tmap_delete(TMap *m, Value key) {
    int at = tmap_find(m, key);
    if (at < 0) return false;
    for (uint32_t i = (uint32_t)at; i + 1 < m->len; i++) {
        m->keys[i] = m->keys[i + 1];
        m->vals[i] = m->vals[i + 1];
    }
    m->len--;
    tmap_index_refill(m);
    return true;
}

// ---- own-property order --------------------------------------------------
//
// JavaScript lists an object's own keys as its array-index keys first, in
// ascending numeric order, then every other key in insertion order. The
// storage keeps insertion order only, so the order is computed where the keys
// are read: Object.keys/values/entries and JSON.stringify are the whole of the
// language's own-key enumeration and both use this.

// An array index is a canonical decimal integer below 2^32-1: digits only, no
// leading zero unless the key is "0" itself.
static bool objmap_index_key(const char *k, uint32_t *out) {
    if (!k || !*k) return false;
    size_t digits = 0;
    uint64_t v = 0;
    for (const char *p = k; *p; p++) {
        if (*p < '0' || *p > '9') return false;
        v = v * 10 + (uint64_t)(*p - '0');
        if (v > 4294967294ULL) return false;
        digits++;
    }
    if (digits > 1 && k[0] == '0') return false;
    *out = (uint32_t)v;
    return true;
}

typedef struct {
    uint32_t value;
    uint32_t pos;
} IndexKey;

static int index_key_cmp(const void *a, const void *b) {
    uint32_t x = ((const IndexKey *)a)->value;
    uint32_t y = ((const IndexKey *)b)->value;
    return x < y ? -1 : x > y;
}

// Writes o->len slot indices to order in enumeration order and returns it.
uint32_t tandem_objmap_order(ObjMap *o, uint32_t *order) {
    uint32_t n = 0;
    IndexKey *idx = o->len ? (IndexKey *)malloc((size_t)o->len * sizeof(IndexKey))
                           : NULL;
    if (idx) {
        for (uint32_t i = 0; i < o->len; i++) {
            uint32_t v;
            if (objmap_index_key(o->keys[i], &v)) {
                idx[n].value = v;
                idx[n].pos = i;
                n++;
            }
        }
        qsort(idx, n, sizeof(IndexKey), index_key_cmp);
        for (uint32_t i = 0; i < n; i++) order[i] = idx[i].pos;
        free(idx);
    }
    uint32_t w = n;
    for (uint32_t i = 0; i < o->len; i++) {
        uint32_t v;
        if (!objmap_index_key(o->keys[i], &v)) order[w++] = i;
    }
    return w;
}

static TMap *map_store(Value self) { return as_tmap(as_inst(self)->fields[0]); }

static const char key_decimal_pairs[200] =
    "00010203040506070809"
    "10111213141516171819"
    "20212223242526272829"
    "30313233343536373839"
    "40414243444546474849"
    "50515253545556575859"
    "60616263646566676869"
    "70717273747576777879"
    "80818283848586878889"
    "90919293949596979899";

static const uint64_t key_decimal_pow10[20] = {
    1ULL, 10ULL, 100ULL, 1000ULL, 10000ULL, 100000ULL, 1000000ULL, 10000000ULL,
    100000000ULL, 1000000000ULL, 10000000000ULL, 100000000000ULL, 1000000000000ULL,
    10000000000000ULL, 100000000000000ULL, 1000000000000000ULL, 10000000000000000ULL,
    100000000000000000ULL, 1000000000000000000ULL, 10000000000000000000ULL,
};

static int key_digit_count(uint64_t u) {
    if (u == 0) return 1;
    int bits = 64 - __builtin_clzll(u);
    int d = (bits * 1233) >> 12;
    if (u < key_decimal_pow10[d]) d--;
    else if (d < 19 && u >= key_decimal_pow10[d + 1]) d++;
    return d + 1;
}

static void key_write_digits(char *dst, uint64_t u, int nd) {
    char *w = dst + nd;
    while (u >= 100) {
        unsigned r = (unsigned)(u % 100);
        u /= 100;
        w -= 2;
        memcpy(w, key_decimal_pairs + r * 2, 2);
    }
    if (u >= 10) {
        w -= 2;
        memcpy(w, key_decimal_pairs + u * 2, 2);
    } else {
        *--w = (char)('0' + u);
    }
}

// The text half and an integral number, in the same bytes concat_text_number_parts
// writes, hashed as they are laid down. A non-integral number or a text half
// longer than the buffer returns false and leaves the caller on the general
// path, which still builds a Str.
static bool key_text_num_bytes(Value text, Value num, char *out, size_t cap,
                               uint32_t *out_len, uint64_t *out_hash,
                               bool *out_ascii, uint32_t *out_cplen, size_t *out_nlen) {
    const char *xdata;
    uint32_t xlen;
    bool xascii;
    uint32_t xcplen;
    if (is_sstr(text)) {
        xlen = sstr_put_bytes(text, out);
        xdata = out;
        xascii = sstr_is_ascii(text);
        xcplen = xascii ? xlen : STR_CPLEN_UNKNOWN;
    } else if (is_str(text)) {
        Str *s = (Str *)to_ptr(text);
        xdata = s->data;
        xlen = s->len;
        xascii = (s->cap & STR_ASCII) != 0 ||
                 (s->cap == 0 && tandem_str_bytes_are_ascii(xdata, xlen));
        xcplen = xascii ? xlen : s->cplen;
    } else {
        return false;
    }
    if (!is_num(num)) return false;
    double d = to_double(num);
    if (!(fabs(d) < 9007199254740992.0)) return false;
    int64_t n = (int64_t)d;
    if ((double)n != d) return false;
    bool negative = n < 0;
    uint64_t u = negative ? (uint64_t)(-n) : (uint64_t)n;
    int ndigits = key_digit_count(u);
    size_t nlen = (size_t)ndigits + (negative ? 1u : 0u);
    size_t len = (size_t)xlen + nlen;
    if (len > cap) return false;
    if (xdata != out) memcpy(out, xdata, xlen);
    char *w = out + xlen;
    if (negative) *w++ = '-';
    key_write_digits(w, u, ndigits);
    uint64_t h = 1469598103934665603ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)(unsigned char)out[i];
        h *= 1099511628211ULL;
    }
    *out_len = (uint32_t)len;
    *out_hash = h;
    *out_ascii = xascii;
    *out_cplen = xcplen;
    *out_nlen = nlen;
    return true;
}

static bool is_plain_map_or_set(Value recv) {
    if (!is_inst(recv)) return false;
    Value cls = as_inst(recv)->klass;
    return cls == tandem_Map_class || cls == tandem_Set_class;
}

Value tandem_map_has_text_num(Value recv, Value text, Value num, int line, int col) {
    if (is_plain_map_or_set(recv)) {
        TMap *m = map_store(recv);
        char buf[64];
        uint32_t len;
        uint64_t hash;
        bool ascii;
        uint32_t cplen;
        size_t nlen;
        if (key_text_num_bytes(text, num, buf, sizeof buf, &len, &hash, &ascii, &cplen,
                               &nlen))
            return tmap_find_hash_bytes(m, buf, len, hash) >= 0 ? V_TRUE : V_FALSE;
        Value key = tandem_str_concat_text_num(text, num);
        return tmap_find(m, key) >= 0 ? V_TRUE : V_FALSE;
    }
    Value key = tandem_str_concat_text_num(text, num);
    return tandem_obj_call(recv, "has", 1, &key, line, col);
}

Value tandem_map_set_text_num(Value recv, Value text, Value num, Value val, int line,
                              int col) {
    if (is_inst(recv) && as_inst(recv)->klass == tandem_Map_class) {
        TMap *m = map_store(recv);
        char buf[64];
        uint32_t len;
        uint64_t hash;
        bool ascii;
        uint32_t cplen;
        size_t nlen;
        if (key_text_num_bytes(text, num, buf, sizeof buf, &len, &hash, &ascii, &cplen,
                               &nlen)) {
            Value key;
            tandem_census_add(SITE_STRING_CONCAT, len);
            if (len <= SSTR_MAX) {
                key = sstr_value(buf, len);
            } else {
                Str *s = tandem_str_alloc(len);
                memcpy(s->data, buf, len);
                s->data[len] = 0;
                s->len = len;
                if (ascii) {
                    s->cap |= STR_ASCII;
                    s->cplen = len;
                } else if (cplen != STR_CPLEN_UNKNOWN) {
                    s->cplen = cplen + (uint32_t)nlen;
                }
                key = ptr_value(s);
            }
            tmap_put_hash(m, key, val, hash);
            return recv;
        }
        Value key = tandem_str_concat_text_num(text, num);
        tmap_put(m, key, val);
        return recv;
    }
    Value key = tandem_str_concat_text_num(text, num);
    Value argv[2] = {key, val};
    return tandem_obj_call(recv, "set", 2, argv, line, col);
}

Value tandem_map_has_num(Value recv, Value key, int line, int col) {
    if (is_plain_map_or_set(recv) && is_num(key)) {
        uint64_t h = tmap_hash_num_value(key);
        return tmap_find_hash_read(map_store(recv), key, h) >= 0 ? V_TRUE : V_FALSE;
    }
    return tandem_obj_call(recv, "has", 1, &key, line, col);
}

Value tandem_set_add_num(Value recv, Value key, int line, int col) {
    if (is_inst(recv) && as_inst(recv)->klass == tandem_Set_class && is_num(key)) {
        TMap *m = map_store(recv);
        tmap_put_hash(m, key, key, tmap_hash_num_value(key));
        return recv;
    }
    return tandem_obj_call(recv, "add", 1, &key, line, col);
}

static Value map_collect(Value self, int mode) {
    // mode 0 keys, 1 values, 2 [key, value] entries
    TMap *m = map_store(self);
    Value out = tandem_array_new(m->len ? m->len : 4);
    for (uint32_t i = 0; i < m->len; i++) {
        if (mode == 0) {
            tandem_array_push(out, m->keys[i]);
        } else if (mode == 1) {
            tandem_array_push(out, m->vals[i]);
        } else {
            Value pair = tandem_array_new(2);
            tandem_array_push(pair, m->keys[i]);
            tandem_array_push(pair, m->vals[i]);
            tandem_array_push(out, pair);
        }
    }
    return out;
}

#define NATIVE(name)                                                           \
    static Value name(Value self, int argc, Value a0, Value a1, Value a2,       \
                      Value a3, Value a4, Value a5)

NATIVE(map_ctor) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    TMap *m = tmap_new();
    as_inst(self)->fields[0] = ptr_value(m);
    if (is_arr(a0)) {
        Arr *pairs = as_arr(a0);
        for (uint32_t i = 0; i < pairs->len; i++) {
            Value pair = pairs->data[i];
            if (!is_arr(pair)) continue;
            Arr *kv = as_arr(pair);
            if (kv->len >= 2) tmap_put(m, kv->data[0], kv->data[1]);
        }
    } else if (is_objmap(a0)) {
        ObjMap *o = (ObjMap *)to_ptr(a0);
        for (uint32_t i = 0; i < o->len; i++)
            tmap_put(m, tandem_str_new(o->keys[i], strlen(o->keys[i])), o->vals[i]);
    }
    return V_UNDEF;
}

NATIVE(map_get) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    TMap *m = map_store(self);
    int at = tmap_find(m, a0);
    return at < 0 ? V_UNDEF : m->vals[at];
}

NATIVE(map_set) {
    (void)argc; (void)a2; (void)a3; (void)a4; (void)a5;
    tmap_put(map_store(self), a0, a1);
    return self;
}

// `Map#getOrInsert(key, value)`: the value already stored under the key, or the
// one given, which is then stored. It is one hash probe rather than a `has` and
// then a `get`, and it returns the stored value either way, so a program that
// seeds defaults does not write the same key twice.
NATIVE(map_get_or_insert) {
    (void)argc; (void)a2; (void)a3; (void)a4; (void)a5;
    TMap *m = map_store(self);
    int at = tmap_find(m, a0);
    if (at >= 0) return m->vals[at];
    tmap_put(m, a0, a1);
    return a1;
}

// `Map#getOrInsertComputed(key, compute)`: the same call, with the default made
// only when it is needed. The callback is handed the key, as the reference
// hands it, and its answer is stored and returned. A compute argument that is
// not a function is refused before the map is touched.
NATIVE(map_get_or_insert_computed) {
    (void)argc; (void)a2; (void)a3; (void)a4; (void)a5;
    TMap *m = map_store(self);
    int at = tmap_find(m, a0);
    if (at >= 0) return m->vals[at];
    // The call itself refuses a compute that is not a function, with the
    // language's own sentence, and it does so before the map is written.
    Value argv[1] = {a0};
    Value made = tandem_call(a1, 1, argv, 0, 0);
    tmap_put(m, a0, made);
    return made;
}

NATIVE(map_has) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return tmap_find(map_store(self), a0) >= 0 ? V_TRUE : V_FALSE;
}

NATIVE(map_delete) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return tmap_delete(map_store(self), a0) ? V_TRUE : V_FALSE;
}

NATIVE(map_clear) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    TMap *m = map_store(self);
    m->len = 0;
    tmap_index_refill(m);
    return V_UNDEF;
}

// A container's three forms are iterators, not arrays: the reference answers an
// iterator, and an array was the one shape a program could tell apart -- `[...]`
// on either works, but `.join` on the answer does not exist in the reference.
// The walk is still map_collect, so there is one of those and three names.
NATIVE(map_keys) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return tandem_iter_over_array(map_collect(self, 0), 0);
}

NATIVE(map_values) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return tandem_iter_over_array(map_collect(self, 1), 0);
}

NATIVE(map_entries) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return tandem_iter_over_array(map_collect(self, 2), 0);
}

// Map.groupBy(items, key): the callback's answer is the key itself, not its
// string form, so a group keyed by the number 1 and one keyed by "1" are two
// entries -- which is the half Object.groupBy cannot offer, because a property
// key is a string. Groups keep insertion order, and the callback gets the value
// and its index.
static void map_group_add(TMap *dst, Value fn, Value item, uint32_t index) {
    Value args[2] = {item, from_double((double)index)};
    Value key = tandem_call(fn, 2, args, 0, 0);
    if (tandem_exception_flag) return;
    int at = tmap_find(dst, key);
    if (at >= 0) {
        tandem_array_push(dst->vals[at], item);
        return;
    }
    Value group = tandem_array_new(4);
    tandem_array_push(group, item);
    tmap_put(dst, key, group);
}

NATIVE(map_group_by) {
    (void)argc; (void)a2; (void)a3; (void)a4; (void)a5;
    Value out = tandem_inst_new(tandem_Map_class);
    as_inst(out)->fields[0] = ptr_value(tmap_new());
    TMap *dst = map_store(out);
    uint32_t index = 0;
    if (is_arr(a0)) {
        Arr *items = as_arr(a0);
        for (uint32_t i = 0; i < items->len; i++)
            map_group_add(dst, a1, items->data[i], index++);
    } else if (a0 != V_UNDEF && a0 != V_NULL) {
        Value it = tandem_iter_begin(a0, 0, 0);
        while (!tandem_iter_done(it)) {
            Value item = tandem_iter_step(it);
            if (tandem_iter_done(it)) break;
            map_group_add(dst, a1, item, index++);
            if (tandem_exception_flag) break;
        }
    }
    return out;
}

NATIVE(map_foreach) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    TMap *m = map_store(self);
    for (uint32_t i = 0; i < m->len; i++) {
        Value args[2] = {m->vals[i], m->keys[i]};
        tandem_call(a0, 2, args, 0, 0);
    }
    return V_UNDEF;
}

NATIVE(map_size) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return from_double((double)map_store(self)->len);
}

NATIVE(set_ctor) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    TMap *m = tmap_new();
    as_inst(self)->fields[0] = ptr_value(m);
    if (is_arr(a0)) {
        Arr *a = as_arr(a0);
        for (uint32_t i = 0; i < a->len; i++) tmap_put(m, a->data[i], a->data[i]);
    } else if (is_str(a0)) {
        Value it = tandem_iter_begin(a0, 0, 0);
        while (!tandem_iter_done(it)) {
            Value ch = tandem_iter_step(it);
            if (!tandem_iter_done(it)) tmap_put(m, ch, ch);
        }
    }
    return V_UNDEF;
}

NATIVE(set_add) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    tmap_put(map_store(self), a0, a0);
    return self;
}

NATIVE(set_has) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return tmap_find(map_store(self), a0) >= 0 ? V_TRUE : V_FALSE;
}

NATIVE(set_delete) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return tmap_delete(map_store(self), a0) ? V_TRUE : V_FALSE;
}

NATIVE(set_clear) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    TMap *m = map_store(self);
    m->len = 0;
    tmap_index_refill(m);
    return V_UNDEF;
}

NATIVE(set_values) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return tandem_iter_over_array(map_collect(self, 1), 0);
}

// A Set stores its element as the key and the value, so its keys are its values
// and an entry is `[element, element]` -- what the reference answers for both.
NATIVE(set_keys) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return tandem_iter_over_array(map_collect(self, 1), 0);
}

NATIVE(set_entries) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return tandem_iter_over_array(map_collect(self, 2), 0);
}

NATIVE(set_foreach) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    TMap *m = map_store(self);
    for (uint32_t i = 0; i < m->len; i++) {
        Value args[1] = {m->vals[i]};
        tandem_call(a0, 1, args, 0, 0);
    }
    return V_UNDEF;
}

// ---- Set algebra ---------------------------------------------------------
//
// The seven methods ES2025 gives a set. A Set files each value as both key and
// value in one TMap, so a membership test is the lookup the constructor and
// `has` already use -- SameValueZero, so a NaN is a member of the set it was
// added to -- and every answer is a fresh set in the receiver's insertion
// order. A Map is a set of its keys here as it is in the reference's set-like
// protocol, so the union of a Map holds the Map's keys.

static void set_algebra_refuse(const char *what) {
    char buf[160];
    snprintf(buf, sizeof buf, "Type error: %s needs a Set or a Map", what);
    tandem_panic(buf, 0, 0);
}

// The TMap behind a set argument, or the refusal when it is not a collection.
// The reference reads any object carrying size, has and keys; the two
// collections are the values here that carry those three.
static TMap *set_argument_store(Value v, const char *what) {
    if (is_inst(v)) {
        Value cls = as_inst(v)->klass;
        if (cls == tandem_Set_class || cls == tandem_Map_class) return map_store(v);
    }
    set_algebra_refuse(what);
    return NULL;
}

static Value set_new_empty(void) {
    Value out = tandem_inst_new(tandem_Set_class);
    as_inst(out)->fields[0] = ptr_value(tmap_new());
    return out;
}

static void set_fill_from(Value out, TMap *from) {
    TMap *dst = map_store(out);
    for (uint32_t i = 0; i < from->len; i++)
        tmap_put(dst, from->keys[i], from->keys[i]);
}

static void set_fill_unseen(Value out, TMap *from, TMap *other) {
    TMap *dst = map_store(out);
    for (uint32_t i = 0; i < from->len; i++)
        if (tmap_find(other, from->keys[i]) < 0)
            tmap_put(dst, from->keys[i], from->keys[i]);
}

static void set_fill_shared(Value out, TMap *from, TMap *other) {
    TMap *dst = map_store(out);
    for (uint32_t i = 0; i < from->len; i++)
        if (tmap_find(other, from->keys[i]) >= 0)
            tmap_put(dst, from->keys[i], from->keys[i]);
}

NATIVE(set_union) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    TMap *mine = map_store(self);
    TMap *theirs = set_argument_store(a0, "Set.prototype.union");
    Value out = set_new_empty();
    set_fill_from(out, mine);
    set_fill_from(out, theirs);
    return out;
}

NATIVE(set_intersection) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    TMap *mine = map_store(self);
    TMap *theirs = set_argument_store(a0, "Set.prototype.intersection");
    Value out = set_new_empty();
    set_fill_shared(out, mine, theirs);
    return out;
}

NATIVE(set_difference) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    TMap *mine = map_store(self);
    TMap *theirs = set_argument_store(a0, "Set.prototype.difference");
    Value out = set_new_empty();
    set_fill_unseen(out, mine, theirs);
    return out;
}

NATIVE(set_symmetric_difference) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    TMap *mine = map_store(self);
    TMap *theirs = set_argument_store(a0, "Set.prototype.symmetricDifference");
    Value out = set_new_empty();
    set_fill_unseen(out, mine, theirs);
    set_fill_unseen(out, theirs, mine);
    return out;
}

NATIVE(set_is_subset_of) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    TMap *mine = map_store(self);
    TMap *theirs = set_argument_store(a0, "Set.prototype.isSubsetOf");
    for (uint32_t i = 0; i < mine->len; i++)
        if (tmap_find(theirs, mine->keys[i]) < 0) return V_FALSE;
    return V_TRUE;
}

NATIVE(set_is_superset_of) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    TMap *mine = map_store(self);
    TMap *theirs = set_argument_store(a0, "Set.prototype.isSupersetOf");
    for (uint32_t i = 0; i < theirs->len; i++)
        if (tmap_find(mine, theirs->keys[i]) < 0) return V_FALSE;
    return V_TRUE;
}

NATIVE(set_is_disjoint_from) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    TMap *mine = map_store(self);
    TMap *theirs = set_argument_store(a0, "Set.prototype.isDisjointFrom");
    for (uint32_t i = 0; i < mine->len; i++)
        if (tmap_find(theirs, mine->keys[i]) >= 0) return V_FALSE;
    return V_TRUE;
}

NATIVE(set_size) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return from_double((double)map_store(self)->len);
}

// The array a `for ... of` loop walks for a Map (entries) or Set (values).
Value tandem_map_iter_source(Value v) {
    if (!is_inst(v)) return V_UNDEF;
    Value cls = as_inst(v)->klass;
    if (cls == tandem_Map_class) return map_collect(v, 2);
    if (cls == tandem_Set_class) return map_collect(v, 1);
    return V_UNDEF;
}

// ---- direct collection entry points --------------------------------------
//
// The compiler's own backend lowers a Map or Set operation to one of these
// calls instead of loading the class and running the method machinery. Each
// one runs the same native the class method names, so the receiver still
// holds its TMap in field 0, insertion order is the table's, and an absent
// key answers undefined.
Value tandem_map_new(Value iterable) {
    Value self = tandem_inst_new(tandem_Map_class);
    map_ctor(self, 1, iterable, V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF);
    return self;
}

Value tandem_map_get(Value map, Value key) {
    TMap *m = map_store(map);
    int at = tmap_find(m, key);
    return at < 0 ? V_UNDEF : m->vals[at];
}

Value tandem_map_set(Value map, Value key, Value value) {
    tmap_put(map_store(map), key, value);
    return map;
}

Value tandem_map_has(Value map, Value key) {
    return tmap_find(map_store(map), key) >= 0 ? V_TRUE : V_FALSE;
}

Value tandem_map_delete(Value map, Value key) {
    return tmap_delete(map_store(map), key) ? V_TRUE : V_FALSE;
}

Value tandem_map_size(Value map) {
    return from_double((double)map_store(map)->len);
}

Value tandem_set_new(Value iterable) {
    Value self = tandem_inst_new(tandem_Set_class);
    set_ctor(self, 1, iterable, V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF);
    return self;
}

Value tandem_set_add(Value set, Value value) {
    tmap_put(map_store(set), value, value);
    return set;
}

Value tandem_set_has(Value set, Value value) {
    return tmap_find(map_store(set), value) >= 0 ? V_TRUE : V_FALSE;
}

Value tandem_set_delete(Value set, Value value) {
    return tmap_delete(map_store(set), value) ? V_TRUE : V_FALSE;
}

Value tandem_set_size(Value set) {
    return from_double((double)map_store(set)->len);
}

static Value native_fn(void *code, int min, int max) {
    return tandem_closure_new(code, (uint32_t)max, FN_BUILTIN, 0, (uint32_t)min,
                              (uint32_t)max);
}

// ---- URLSearchParams ------------------------------------------------------
//
// A list of key/value pairs, in order, with duplicates allowed: `a=1&a=2` reads
// back as two entries. That is why it is an array and not a map, and it is why
// `get` returns the first and `getAll` returns them all.
//
// It is reached as `url.searchParams(text)` rather than through `new`, so the
// compiler needs no special case for the name: the constructor is a host
// function that returns an instance, and its methods resolve at runtime like
// any other native method.
//
// Encoding is application/x-www-form-urlencoded: a space is '+', and everything
// that is not unreserved is percent-encoded.

Value tandem_Params_class = 0;

static Arr *params_pairs(Value self) { return as_arr(as_inst(self)->fields[0]); }

static char *query_decode(const char *s) {
    size_t n = strlen(s);
    char *plus = (char *)malloc(n + 1);
    if (!plus) abort();
    for (size_t i = 0; i <= n; i++) plus[i] = s[i] == '+' ? ' ' : s[i];
    char *out = tandem_url_decode(plus);
    free(plus);
    return out;
}

static char *query_encode(const char *s) {
    char *enc = tandem_url_encode(s, false);
    for (char *p = enc; *p; p++) {
        if (p[0] == '%' && p[1] == '2' && p[2] == '0') {
            p[0] = '+';
            memmove(p + 1, p + 3, strlen(p + 3) + 1);
        }
    }
    return enc;
}

static void params_add(Value self, const char *k, const char *v) {
    Arr *pairs = params_pairs(self);
    Value pair = tandem_array_new(2);
    tandem_array_push(pair, tandem_str_new(k, strlen(k)));
    tandem_array_push(pair, tandem_str_new(v, strlen(v)));
    tandem_array_push(ptr_value(pairs), pair);
}

static bool params_same_key(Value a, Value b) {
    if (a == b) return true;
    if (is_str(a) && is_str(b)) return tandem_str_eq(a, b);
    return false;
}

static void params_parse_into(Value self, const char *text) {
    const char *p = text;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t n = amp ? (size_t)(amp - p) : strlen(p);
        if (n) {
            const char *eq = memchr(p, '=', n);
            size_t klen = eq ? (size_t)(eq - p) : n;
            char *key = (char *)malloc(klen + 1);
            if (!key) abort();
            memcpy(key, p, klen);
            key[klen] = '\0';
            char *val = (char *)malloc(1);
            if (!val) abort();
            val[0] = '\0';
            if (eq) {
                size_t vlen = n - klen - 1;
                free(val);
                val = (char *)malloc(vlen + 1);
                if (!val) abort();
                memcpy(val, eq + 1, vlen);
                val[vlen] = '\0';
            }
            char *dk = query_decode(key);
            char *dv = query_decode(val);
            params_add(self, dk, dv);
            free(key);
            free(val);
            free(dk);
            free(dv);
        }
        if (!amp) break;
        p = amp + 1;
    }
}

NATIVE(params_ctor) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    as_inst(self)->fields[0] = tandem_array_new(4);
    if (is_str(a0)) params_parse_into(self, str_view(a0)->data);
    return V_UNDEF;
}

NATIVE(params_append) {
    (void)argc; (void)a2; (void)a3; (void)a4; (void)a5;
    Value k = tandem_str_from_value(a0);
    Value v = tandem_str_from_value(a1);
    params_add(self, str_view(k)->data, str_view(v)->data);
    return V_UNDEF;
}

NATIVE(params_get) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    Value key = tandem_str_from_value(a0);
    Arr *pairs = params_pairs(self);
    for (uint32_t i = 0; i < pairs->len; i++) {
        Arr *pair = as_arr(pairs->data[i]);
        if (params_same_key(pair->data[0], key)) return pair->data[1];
    }
    return V_UNDEF;
}

NATIVE(params_get_all) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    Value key = tandem_str_from_value(a0);
    Arr *pairs = params_pairs(self);
    Value out = tandem_array_new(2);
    for (uint32_t i = 0; i < pairs->len; i++) {
        Arr *pair = as_arr(pairs->data[i]);
        if (params_same_key(pair->data[0], key)) tandem_array_push(out, pair->data[1]);
    }
    return out;
}

NATIVE(params_set) {
    (void)argc; (void)a2; (void)a3; (void)a4; (void)a5;
    Value key = tandem_str_from_value(a0);
    Value val = tandem_str_from_value(a1);
    Arr *pairs = params_pairs(self);
    // The first entry keeps its place, which is what the standard says; every
    // later one with the same key goes.
    bool placed = false;
    for (uint32_t i = 0; i < pairs->len;) {
        Arr *pair = as_arr(pairs->data[i]);
        if (params_same_key(pair->data[0], key)) {
            if (!placed) {
                pair->data[1] = val;
                placed = true;
                i++;
                continue;
            }
            for (uint32_t j = i; j + 1 < pairs->len; j++)
                pairs->data[j] = pairs->data[j + 1];
            pairs->len--;
            continue;
        }
        i++;
    }
    if (!placed) params_add(self, str_view(key)->data, str_view(val)->data);
    return V_UNDEF;
}

NATIVE(params_delete) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    Value key = tandem_str_from_value(a0);
    Arr *pairs = params_pairs(self);
    for (uint32_t i = 0; i < pairs->len;) {
        Arr *pair = as_arr(pairs->data[i]);
        if (params_same_key(pair->data[0], key)) {
            for (uint32_t j = i; j + 1 < pairs->len; j++)
                pairs->data[j] = pairs->data[j + 1];
            pairs->len--;
            continue;
        }
        i++;
    }
    return V_UNDEF;
}

NATIVE(params_has) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    Value key = tandem_str_from_value(a0);
    Arr *pairs = params_pairs(self);
    for (uint32_t i = 0; i < pairs->len; i++) {
        Arr *pair = as_arr(pairs->data[i]);
        if (params_same_key(pair->data[0], key)) return V_TRUE;
    }
    return V_FALSE;
}

NATIVE(params_size) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return from_double((double)params_pairs(self)->len);
}

NATIVE(params_keys) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    Arr *pairs = params_pairs(self);
    Value out = tandem_array_new(pairs->len ? pairs->len : 2);
    for (uint32_t i = 0; i < pairs->len; i++)
        tandem_array_push(out, as_arr(pairs->data[i])->data[0]);
    return out;
}

NATIVE(params_values) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    Arr *pairs = params_pairs(self);
    Value out = tandem_array_new(pairs->len ? pairs->len : 2);
    for (uint32_t i = 0; i < pairs->len; i++)
        tandem_array_push(out, as_arr(pairs->data[i])->data[1]);
    return out;
}

NATIVE(params_entries) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    Arr *pairs = params_pairs(self);
    Value out = tandem_array_new(pairs->len ? pairs->len : 2);
    for (uint32_t i = 0; i < pairs->len; i++) {
        Arr *pair = as_arr(pairs->data[i]);
        Value copy = tandem_array_new(2);
        tandem_array_push(copy, pair->data[0]);
        tandem_array_push(copy, pair->data[1]);
        tandem_array_push(out, copy);
    }
    return out;
}

NATIVE(params_foreach) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    Arr *pairs = params_pairs(self);
    for (uint32_t i = 0; i < pairs->len; i++) {
        Arr *pair = as_arr(pairs->data[i]);
        Value args[2] = {pair->data[1], pair->data[0]};
        tandem_call(a0, 2, args, 0, 0);
    }
    return V_UNDEF;
}

NATIVE(params_to_string) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    Arr *pairs = params_pairs(self);
    // Encoded first, so the buffer can be sized once: a pair is key=value&.
    size_t total = 1;
    char **keys = (char **)malloc((pairs->len ? pairs->len : 1) * sizeof(char *));
    char **vals = (char **)malloc((pairs->len ? pairs->len : 1) * sizeof(char *));
    if (!keys || !vals) abort();
    for (uint32_t i = 0; i < pairs->len; i++) {
        Arr *pair = as_arr(pairs->data[i]);
        keys[i] = query_encode(str_view(pair->data[0])->data);
        vals[i] = query_encode(str_view(pair->data[1])->data);
        total += strlen(keys[i]) + strlen(vals[i]) + (i ? 2 : 1);
    }
    char *out = (char *)malloc(total);
    if (!out) abort();
    size_t at = 0;
    for (uint32_t i = 0; i < pairs->len; i++) {
        if (i) out[at++] = '&';
        size_t kn = strlen(keys[i]);
        memcpy(out + at, keys[i], kn);
        at += kn;
        out[at++] = '=';
        size_t vn = strlen(vals[i]);
        memcpy(out + at, vals[i], vn);
        at += vn;
        free(keys[i]);
        free(vals[i]);
    }
    free(keys);
    free(vals);
    out[at] = '\0';
    Value r = tandem_str_new(out, at);
    free(out);
    return r;
}


// url.searchParams(text): a fresh URLSearchParams holding the text's pairs.
// This is the door the namespace uses, so no compiler special case for the
// class name is needed.
Value tandem_params_new(const char *text) {
    Value inst = tandem_inst_new(tandem_Params_class);
    as_inst(inst)->fields[0] = tandem_array_new(4);
    if (text && *text) params_parse_into(inst, text);
    return inst;
}

void tandem_maps_init(void) {
    static const char *map_fields[] = {"__data"};
    tandem_Map_class =
        tandem_class_new("Map", V_UNDEF, 1, map_fields, 0, NULL);
    tandem_class_set_ctor(tandem_Map_class, native_fn((void *)map_ctor, 0, 1));
    tandem_class_add_method(tandem_Map_class, "get", native_fn((void *)map_get, 1, 1),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Map_class, "set", native_fn((void *)map_set, 2, 2),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Map_class, "getOrInsert",
                            native_fn((void *)map_get_or_insert, 2, 2),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Map_class, "getOrInsertComputed",
                            native_fn((void *)map_get_or_insert_computed, 2, 2),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Map_class, "has", native_fn((void *)map_has, 1, 1),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Map_class, "delete",
                            native_fn((void *)map_delete, 1, 1), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Map_class, "clear",
                            native_fn((void *)map_clear, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Map_class, "keys", native_fn((void *)map_keys, 0, 0),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Map_class, "values",
                            native_fn((void *)map_values, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Map_class, "entries",
                            native_fn((void *)map_entries, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Map_class, "forEach",
                            native_fn((void *)map_foreach, 1, 1), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Map_class, "groupBy",
                            native_fn((void *)map_group_by, 2, 2), METHOD_STATIC);
    tandem_class_add_method(tandem_Map_class, "size", native_fn((void *)map_size, 0, 0),
                            METHOD_GETTER);

    static const char *set_fields[] = {"__data"};
    tandem_Set_class =
        tandem_class_new("Set", V_UNDEF, 1, set_fields, 0, NULL);
    tandem_class_set_ctor(tandem_Set_class, native_fn((void *)set_ctor, 0, 1));
    tandem_class_add_method(tandem_Set_class, "add", native_fn((void *)set_add, 1, 1),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Set_class, "has", native_fn((void *)set_has, 1, 1),
                            METHOD_INSTANCE);
    tandem_class_add_method(tandem_Set_class, "delete",
                            native_fn((void *)set_delete, 1, 1), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Set_class, "clear",
                            native_fn((void *)set_clear, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Set_class, "values",
                            native_fn((void *)set_values, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Set_class, "keys",
                            native_fn((void *)set_keys, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Set_class, "entries",
                            native_fn((void *)set_entries, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Set_class, "forEach",
                            native_fn((void *)set_foreach, 1, 1), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Set_class, "union",
                            native_fn((void *)set_union, 1, 1), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Set_class, "intersection",
                            native_fn((void *)set_intersection, 1, 1), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Set_class, "difference",
                            native_fn((void *)set_difference, 1, 1), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Set_class, "symmetricDifference",
                            native_fn((void *)set_symmetric_difference, 1, 1), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Set_class, "isSubsetOf",
                            native_fn((void *)set_is_subset_of, 1, 1), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Set_class, "isSupersetOf",
                            native_fn((void *)set_is_superset_of, 1, 1), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Set_class, "isDisjointFrom",
                            native_fn((void *)set_is_disjoint_from, 1, 1), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Set_class, "size", native_fn((void *)set_size, 0, 0),
                            METHOD_GETTER);

#ifndef TANDEM_ALLOC_TIER
    static const char *params_fields[] = {"__data"};
    tandem_Params_class =
        tandem_class_new("URLSearchParams", V_UNDEF, 1, params_fields, 0, NULL);
    tandem_class_set_ctor(tandem_Params_class,
                          native_fn((void *)params_ctor, 0, 1));
    tandem_class_add_method(tandem_Params_class, "append",
                            native_fn((void *)params_append, 2, 2), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Params_class, "get",
                            native_fn((void *)params_get, 1, 1), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Params_class, "getAll",
                            native_fn((void *)params_get_all, 1, 1), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Params_class, "set",
                            native_fn((void *)params_set, 2, 2), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Params_class, "delete",
                            native_fn((void *)params_delete, 1, 1), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Params_class, "has",
                            native_fn((void *)params_has, 1, 1), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Params_class, "toString",
                            native_fn((void *)params_to_string, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Params_class, "keys",
                            native_fn((void *)params_keys, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Params_class, "values",
                            native_fn((void *)params_values, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Params_class, "entries",
                            native_fn((void *)params_entries, 0, 0), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Params_class, "forEach",
                            native_fn((void *)params_foreach, 1, 1), METHOD_INSTANCE);
    tandem_class_add_method(tandem_Params_class, "size",
                            native_fn((void *)params_size, 0, 0), METHOD_GETTER);
#endif
}

// The method-resolution cache holds Values but is only a cache: a collection
// drops it rather than treating every entry as a root.
void tandem_gc_clear_caches(void) { res_cache_clear(); }

// ---- Error ----------------------------------------------------------------
//
// `Error` is a class like any other -- three fields and a real constructor --
// whose class object and constructor are made here instead of by generated
// code. The declaration the compiler types is analyze.c's declare_error_class,
// and the two must agree on the field order below.
//
// Two things make it an error rather than a data record: it reads as
// "<name>: <message>", and it keeps the stack of the `new` that made it. The
// name defaults to the class actually constructed, so a subclass gets its own
// name without writing anything.

#define ERROR_FIELD_MESSAGE 0u
#define ERROR_FIELD_NAME 1u
#define ERROR_FIELD_STACK 2u
#define ERROR_FIELD_CAUSE 3u

Value tandem_Error_class;
Value tandem_TypeError_class;
Value tandem_RangeError_class;
Value tandem_SyntaxError_class;
Value tandem_ReferenceError_class;
Value tandem_EvalError_class;
Value tandem_URIError_class;
Value tandem_AggregateError_class;

// What an error reads as: the text of `String(e)`, `e + ""` and an uncaught
// report.
Value tandem_error_to_string(Value v) {
    Inst *inst = as_inst(v);
    Value name = tandem_str_from_value(inst->fields[ERROR_FIELD_NAME]);
    Value msg = tandem_str_from_value(inst->fields[ERROR_FIELD_MESSAGE]);
    char *buf = NULL;
    size_t len = 0, cap = 0;
    tandem_buf_str(&buf, &len, &cap, str_view(name)->data);
    // An error with no message reads as its name alone: `String(new Error())` is
    // "Error", not "Error: " with the separator hanging.
    if (str_view(msg)->len > 0) {
        tandem_buf_str(&buf, &len, &cap, ": ");
        tandem_buf_str(&buf, &len, &cap, str_view(msg)->data);
    }
    Value out = tandem_str_new(buf ? buf : "", len);
    free(buf);
    return out;
}

// A runtime throw names its own class at the front of its text -- "RangeError:
// Invalid code point 1" from `String.fromCodePoint`, the older "Type error: ..."
// spelling in the compiler-generated checks. That text belongs to an error of
// that class, so the class is what gets built and the name goes into the name
// field where a program reads it: `e.name` is "RangeError", `e.message` is what
// followed the prefix, and `String(e)` reads exactly as it did before, because
// the two halves are joined again for display. Without this a caught runtime
// error answered "Error" to `e.name` and had to be recognised by its message
// text, which no `instanceof` or `switch (e.name)` can do.
static Value error_class_of_text(const char *message, const char **rest) {
    static const struct {
        const char *prefix;
        Value *cls;
    } names[] = {
        {"RangeError: ", &tandem_RangeError_class},
        {"TypeError: ", &tandem_TypeError_class},
        {"SyntaxError: ", &tandem_SyntaxError_class},
        {"ReferenceError: ", &tandem_ReferenceError_class},
        {"EvalError: ", &tandem_EvalError_class},
        {"URIError: ", &tandem_URIError_class},
        {"AggregateError: ", &tandem_AggregateError_class},
        {"Range error: ", &tandem_RangeError_class},
        {"Type error: ", &tandem_TypeError_class},
        {"Syntax error: ", &tandem_SyntaxError_class},
    };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        size_t n = strlen(names[i].prefix);
        if (strncmp(message, names[i].prefix, n) == 0 && is_class(*names[i].cls)) {
            *rest = message + n;
            return *names[i].cls;
        }
    }
    *rest = message;
    return tandem_Error_class;
}

// An Error from C, for a runtime operation that has a `.message` to give and
// wants to be catchable. The class is built by tandem_errors_init, and a message
// that opens with a class name is given to that class rather than to Error.
Value tandem_error_new(const char *message) {
    const char *rest = message;
    Value cls = error_class_of_text(message, &rest);
    Value argv[1] = {tandem_str_new(rest, strlen(rest))};
    return tandem_new(cls, 1, argv, 0, 0);
}

bool tandem_is_error(Value v) {
    if (!is_inst(v) || !is_class(tandem_Error_class)) return false;
    for (Value c = as_inst(v)->klass; is_class(c); c = as_class(c)->parent) {
        if (c == tandem_Error_class) return true;
    }
    return false;
}

// The stack an error was made with, for the uncaught report, which has already
// printed the first line as the message.
Value tandem_error_stack(Value v) {
    return tandem_str_from_value(as_inst(v)->fields[ERROR_FIELD_STACK]);
}

// The stack: "Name: message", then the construction site, then every frame the
// runtime can name. Every named function keeps a frame (see tandem_frame_push),
// so this is the whole path that reached the construction site.
static Value error_stack(Value self) {
    Value head = tandem_error_to_string(self);
    char *buf = NULL;
    size_t len = 0, cap = 0;
    tandem_buf_str(&buf, &len, &cap, str_view(head)->data);
    const char *file = tandem_here_file;
    int line = 0, col = 0;
    if (g_ctor_depth > 0) {
        const CtorSite *site = &g_ctor_sites[g_ctor_depth - 1];
        file = site->file;
        line = site->line;
        col = site->col;
    }
    if (line > 0) {
        char at[512];
        snprintf(at, sizeof at, "\n  at %s:%d:%d", file ? file : "tandem", line, col);
        tandem_buf_str(&buf, &len, &cap, at);
    }
    char trace[2048];
    size_t used = tandem_frame_trace(trace, sizeof trace);
    if (used > 0) tandem_buf_add(&buf, &len, &cap, trace, used);
    Value out = tandem_str_new(buf ? buf : "", len);
    free(buf);
    return out;
}

NATIVE(error_ctor) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    Inst *inst = as_inst(self);
    // No message is an empty one, and anything else is what `String` would
    // make of it: `new Error(code)` keeps the number as text.
    bool empty = a0 == V_UNDEF || a0 == V_NULL;
    inst->fields[ERROR_FIELD_MESSAGE] =
        empty ? tandem_str_new("", 0) : tandem_str_from_value(a0);
    const char *name = tandem_class_name_of(self);
    inst->fields[ERROR_FIELD_NAME] = tandem_str_new(name, strlen(name));
    // The second argument is the options object, and the one option is `cause`:
    // the error that made this one be raised, which is how a rethrow keeps the
    // chain it came from instead of replacing it. Anything that is not a record
    // with a `cause` field leaves the cause unset, as an options argument that
    // carries nothing does in the reference.
    Value cause = V_UNDEF;
    if (is_objmap(a1)) {
        cause = tandem_objmap_get(a1, "cause", 0, 0);
    } else if (is_inst(a1)) {
        int idx = find_field(as_inst(a1)->klass, "cause");
        if (idx >= 0) cause = as_inst(a1)->fields[idx];
    }
    inst->fields[ERROR_FIELD_CAUSE] = cause;
    inst->fields[ERROR_FIELD_STACK] = error_stack(self);
    return V_UNDEF;
}

NATIVE(error_is_error_static) {
    (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return tandem_is_error(a0) ? V_TRUE : V_FALSE;
}

NATIVE(error_to_string_method) {
    (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return tandem_error_to_string(self);
}

// ---- DynError ------------------------------------------------------------
//
// A dynamic-library failure is an `Error` subclass carrying a `code` from a
// closed set (docs/dynamic-libraries.md), so `catch (e)` can tell a missing
// library from a library built for another ABI without reading the message.
// It is made here rather than by generated code because the loader is runtime
// code and has no Tandem class declaration to build from; the field order is
// the parent's four and then `code`.

#define ERROR_FIELD_CODE 4u
#define DYN_ERROR_CLASS     (tandem_DynError_class)
Value tandem_DynError_class;

// `new DynError(message, code)`: the four fields the parent's constructor
// fills, plus the code. Nothing here reads an options object, because the
// loader is the only thing that makes one and it always has both strings.
NATIVE(dyn_error_ctor) {
    (void)argc; (void)a2; (void)a3; (void)a4; (void)a5;
    Inst *inst = as_inst(self);
    inst->fields[ERROR_FIELD_MESSAGE] = tandem_str_from_value(a0);
    inst->fields[ERROR_FIELD_NAME] = tandem_str_new("DynError", 8);
    inst->fields[ERROR_FIELD_CAUSE] = V_UNDEF;
    inst->fields[ERROR_FIELD_STACK] = error_stack(self);
    inst->fields[ERROR_FIELD_CODE] = tandem_str_from_value(a1);
    return V_UNDEF;
}

static Value dyn_error_class(void) {
    if (is_class(DYN_ERROR_CLASS)) return DYN_ERROR_CLASS;
    static const char *fields[] = {"code"};
    Value cls = tandem_class_new("DynError", tandem_Error_class, 1, fields, 0, NULL);
    tandem_class_set_ctor(cls, native_fn((void *)dyn_error_ctor, 1, 2));
    tandem_class_add_method(cls, "toString",
                            native_fn((void *)error_to_string_method, 0, 0),
                            METHOD_INSTANCE);
    DYN_ERROR_CLASS = cls;
    tandem_gc_add_root(&DYN_ERROR_CLASS);
    return cls;
}

void tandem_dyn_error(const char *code, const char *message) {
    Value argv[2] = {tandem_str_new(message, strlen(message)), tandem_str_new(code, strlen(code))};
    tandem_throw(tandem_new(dyn_error_class(), 2, argv, 0, 0));
}

void tandem_errors_init(void) {
    static const char *error_fields[] = {"message", "name", "stack", "cause"};
    tandem_Error_class = tandem_class_new("Error", V_UNDEF, 4, error_fields, 0, NULL);
    tandem_class_set_ctor(tandem_Error_class, native_fn((void *)error_ctor, 0, 2));
    tandem_class_add_method(tandem_Error_class, "toString",
                            native_fn((void *)error_to_string_method, 0, 0),
                            METHOD_INSTANCE);
    // Every error answers this, including the seven subclasses: the lookup walks
    // the chain, so `TypeError.isError(x)` reaches the same function.
    tandem_class_add_method(tandem_Error_class, "isError",
                            native_fn((void *)error_is_error_static, 1, 1),
                            METHOD_STATIC);
    // The seven classes a program catches by name. Each is a subclass with no
    // fields of its own, so it inherits the error's three -- which is what makes
    // `instanceof Error` hold and keeps `error_ctor`'s field indices valid. The
    // name field takes the class that was constructed, so `String(e)` reads
    // "TypeError: x", exactly as a user subclass of Error already reads.
    static const char *const named[] = {
        "TypeError", "RangeError", "SyntaxError", "ReferenceError",
        "EvalError", "URIError", "AggregateError"};
    Value *slots[] = {&tandem_TypeError_class, &tandem_RangeError_class,
                      &tandem_SyntaxError_class, &tandem_ReferenceError_class,
                      &tandem_EvalError_class, &tandem_URIError_class,
                      &tandem_AggregateError_class};
    for (size_t i = 0; i < sizeof named / sizeof named[0]; i++) {
        Value cls = tandem_class_new(named[i], tandem_Error_class, 0, NULL, 0, NULL);
        tandem_class_set_ctor(cls, native_fn((void *)error_ctor, 0, 2));
        tandem_class_add_method(cls, "toString",
                                native_fn((void *)error_to_string_method, 0, 0),
                                METHOD_INSTANCE);
        *slots[i] = cls;
    }
}

// ---- structuredClone ------------------------------------------------------
//
// Node's algorithm for the value types this runtime has, and node's answers
// where they differ from a JSON round trip:
//
//   - a class instance clones to a *plain object* of its own fields. T_INST
//     carries the class and the clone must not, so the result is built as an
//     object map: a method is not reachable on it, which is node's behaviour
//     (`typeof clone.m === "undefined"`) rather than an accident of this code.
//   - a Date clones as a Date holding the same millisecond count; a Map and a
//     Set clone as containers with cloned keys and values.
//   - a cycle survives, which is why the new container is registered in the
//     visited table *before* its children are walked.
//   - a function, or anything else with no clone, throws a catchable
//     DataCloneError rather than returning a half-copied graph.
typedef struct {
    Value old;
    Value neu;
} CloneRec;

typedef struct {
    CloneRec *recs;
    size_t len, cap;
} CloneTab;

// The table is malloc'd, not a collector root, and the half-built graph is
// reachable only from it and from the C locals of this walk. That is safe for
// one reason: the collector scans the C stack conservatively (core.c's
// scan_stack_range, plus the setjmp spill of the callee-saved registers), so
// every `out` under construction is a live local while its children are being
// cloned, and cloning itself allocates -- which is what can trigger a
// collection. Anything that ever walks a graph from a place where the parent is
// not on the C stack has to register this table instead.

static Value clone_not_clonable(CloneTab *t, const char *what) {
    // tandem_throw unwinds past the caller's free(), so the table is dropped
    // here: a failed clone must not leak the visited records.
    if (t) {
        free(t->recs);
        t->recs = NULL;
        t->len = t->cap = 0;
    }
    char buf[96];
    snprintf(buf, sizeof buf, "%s could not be cloned.", what);
    Value err = tandem_error_new(buf);
    as_inst(err)->fields[1] = tandem_str_new("DataCloneError", 14);
    tandem_throw(err);
    return V_UNDEF;
}

static Value clone_lookup(CloneTab *t, Value old) {
    for (size_t i = 0; i < t->len; i++)
        if (t->recs[i].old == old) return t->recs[i].neu;
    return V_UNDEF;
}

static void clone_register(CloneTab *t, Value old, Value neu) {
    if (t->len == t->cap) {
        t->cap = t->cap ? t->cap * 2 : 16;
        t->recs = (CloneRec *)realloc(t->recs, t->cap * sizeof(CloneRec));
    }
    t->recs[t->len].old = old;
    t->recs[t->len].neu = neu;
    t->len++;
}

static Value clone_value(Value v, CloneTab *t) {
    if (!is_ptr(v)) return v;
    Obj *o = (Obj *)to_ptr(v);
    if (o->tag == T_STR) return v;
    Value seen = clone_lookup(t, v);
    if (seen != V_UNDEF) return seen;
    switch (o->tag) {
        case T_ARR: {
            Arr *a = (Arr *)o;
            Value out = tandem_array_new(a->len ? a->len : 4);
            clone_register(t, v, out);
            for (uint32_t i = 0; i < a->len; i++)
                tandem_array_push(out, clone_value(a->data[i], t));
            return out;
        }
        case T_OBJMAP: {
            ObjMap *m = (ObjMap *)o;
            Value out = tandem_objmap_new();
            clone_register(t, v, out);
            for (uint32_t i = 0; i < m->len; i++)
                tandem_objmap_set(out, m->keys[i], clone_value(m->vals[i], t));
            return out;
        }
        case T_INST: {
            Inst *inst = (Inst *)o;
            Value cls = inst->klass;
            if (cls == tandem_Date_class) {
                Value out = tandem_inst_new(tandem_Date_class);
                clone_register(t, v, out);
                as_inst(out)->fields[0] = clone_value(inst->fields[0], t);
                return out;
            }
            if (cls == tandem_Map_class || cls == tandem_Set_class) {
                TMap *src = as_tmap(inst->fields[0]);
                Value out = tandem_inst_new(cls);
                clone_register(t, v, out);
                TMap *dst = tmap_new();
                as_inst(out)->fields[0] = ptr_value(dst);
                for (uint32_t i = 0; i < src->len; i++) {
                    if (cls == tandem_Map_class)
                        tmap_put(dst, clone_value(src->keys[i], t),
                                 clone_value(src->vals[i], t));
                    else {
                        // A Set stores its element in both halves of the
                        // storage (see set_add); the clone goes in both, or
                        // the value half would keep a pointer into the original.
                        Value elem = clone_value(src->vals[i], t);
                        tmap_put(dst, elem, elem);
                    }
                }
                return out;
            }
            Class *c = as_class(cls);
            Value out = tandem_objmap_new();
            clone_register(t, v, out);
            for (uint32_t i = 0; i < c->nfields; i++)
                tandem_objmap_set(out, c->fields[i], clone_value(inst->fields[i], t));
            return out;
        }
        case T_FN: return clone_not_clonable(t, "a function");
        case T_BOUND:
        case T_MBOUND: return clone_not_clonable(t, "a bound function");
        case T_PARTIAL: return clone_not_clonable(t, "a bound function");
        case T_CLASS: return clone_not_clonable(t, "a class");
        case T_CORO: return clone_not_clonable(t, "a coroutine");
        case T_PROMISE: return clone_not_clonable(t, "a promise");
        case T_REGEX: return clone_not_clonable(t, "a regular expression");
        case T_MANUAL: return clone_not_clonable(t, "a memory buffer");
        default: return clone_not_clonable(t, "this value");
    }
}

Value tandem_b_structuredclone(Value self, int argc, Value a0, Value a1, Value a2,
                               Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    CloneTab tab = {0};
    Value out = clone_value(a0, &tab);
    free(tab.recs);
    return out;
}
