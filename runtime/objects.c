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
    if (is_inst(v)) return as_str(as_class(as_inst(v)->klass)->name)->data;
    if (is_class(v)) return as_str(as_class(v)->name)->data;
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
    size_t size = sizeof(Inst) + sizeof(Value) * (size_t)c->nfields;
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
    tandem_invoke(inst, c->ctor, argc, argv, line, col);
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
        Value fn = tandem_objmap_get(obj, name, line, col);
        return tandem_call(fn, argc, argv, line, col);
    }
    int id = tandem_method_id(obj, name);
    if (id) return tandem_method_call((uint32_t)id, obj, argc, argv, line, col);
    char buf[256];
    snprintf(buf, sizeof buf, "Type error: %s has no method '%s'",
             tandem_value_type_name(obj), name);
    tandem_panic(buf, line, col);
    return V_UNDEF;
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
    tandem_buf_str(out, len, cap, as_str(c->name)->data);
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
    tandem_buf_str(out, len, cap, as_str(as_class(v)->name)->data);
    tandem_buf_str(out, len, cap, "]");
}

// String(instance): a user-defined toString() wins; otherwise the fields.
Value tandem_str_from_instance(Value v) {
    static bool busy = false;
    Inst *inst = as_inst(v);
    Value method = resolve(inst->klass, "toString")->method;
    if (method != V_UNDEF && !busy) {
        busy = true;
        Value argv[1] = {V_UNDEF};
        Value r = tandem_invoke(v, method, 0, argv, 0, 0);
        busy = false;
        if (is_str(r)) return r;
        return tandem_str_from_value(r);
    }
    char *buf = NULL;
    size_t len = 0, cap = 0;
    tandem_format_instance(v, &buf, &len, &cap, false);
    Value out = tandem_str_new(buf ? buf : "", len);
    free(buf);
    return out;
}

// ---- plain object maps ---------------------------------------------------
// Object literals and JSON.parse produce these: an insertion-ordered,
// string-keyed map. Like everything else in the runtime they live in the
// arena, so the storage is allocated, never freed.

Value tandem_objmap_new(void) {
    ObjMap *o = (ObjMap *)tandem_alloc(sizeof(ObjMap));
    o->h.tag = T_OBJMAP;
    o->h.size = sizeof(ObjMap);
    o->len = 0;
    o->cap = 0;
    o->keys = NULL;
    o->vals = NULL;
    return ptr_value(o);
}

static int objmap_find(const ObjMap *o, const char *key) {
    for (uint32_t i = 0; i < o->len; i++) {
        if (strcmp(o->keys[i], key) == 0) return (int)i;
    }
    return -1;
}

bool tandem_objmap_has(Value obj, const char *key) {
    return is_objmap(obj) && objmap_find((ObjMap *)to_ptr(obj), key) >= 0;
}

void tandem_objmap_set(Value obj, const char *key, Value v) {
    ObjMap *o = (ObjMap *)to_ptr(obj);
    int at = objmap_find(o, key);
    if (at >= 0) {
        o->vals[at] = v;
        return;
    }
    if (o->len == o->cap) {
        uint32_t cap = o->cap ? o->cap * 2 : 4;
        char **keys = (char **)tandem_alloc(sizeof(char *) * cap);
        Value *vals = (Value *)tandem_alloc(sizeof(Value) * cap);
        for (uint32_t i = 0; i < o->len; i++) {
            keys[i] = o->keys[i];
            vals[i] = o->vals[i];
        }
        o->keys = keys;
        o->vals = vals;
        o->cap = cap;
    }
    size_t n = strlen(key) + 1;
    char *copy = (char *)tandem_alloc(n);
    memcpy(copy, key, n);
    o->keys[o->len] = copy;
    o->vals[o->len] = v;
    o->len++;
}

Value tandem_objmap_get(Value obj, const char *key, int line, int col) {
    ObjMap *o = (ObjMap *)to_ptr(obj);
    int at = objmap_find(o, key);
    if (at < 0) {
        char buf[200];
        snprintf(buf, sizeof buf, "Type error: object has no property '%s'", key);
        tandem_panic(buf, line, col);
    }
    return o->vals[at];
}

// The method-resolution cache holds Values but is only a cache: a collection
// drops it rather than treating every entry as a root.
void tandem_gc_clear_caches(void) { res_cache_clear(); }
