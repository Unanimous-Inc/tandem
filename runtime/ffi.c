// The C side of the extern surface: the two foreign value types, and binding a
// lazily loaded symbol.
//
// A `cstring` and a `ptr` are both a machine address held in a Tandem value.
// The address lives in a heap object so the collector scans the value like any
// other, but the bytes it points at belong to whoever the program handed them
// to: nothing here frees an address a C library returned, and `cstrFree` frees
// only the buffer `cstr` allocated itself. That rule is the whole ownership
// story, and it is written down in docs/ffi.md.

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tandem.h"

static Foreign *foreign_alloc(void) {
    Foreign *o = (Foreign *)tandem_alloc(sizeof(Foreign));
    o->h.tag = T_FOREIGN;
    o->h.size = (uint32_t)sizeof(Foreign);
    o->p = NULL;
    o->len = 0;
    o->owned = 0;
    return o;
}

static bool is_foreign(Value v) {
    return is_ptr(v) && ((Obj *)to_ptr(v))->tag == T_FOREIGN;
}

// A `ptr`: an address with no type, kept exactly as C gave it.
Value tandem_ffi_ptr_view(void *p) {
    Foreign *o = foreign_alloc();
    o->p = p;
    return ptr_value(o);
}

void *tandem_ffi_ptr_value(Value v) {
    if (!is_foreign(v)) return NULL;
    return ((Foreign *)to_ptr(v))->p;
}

// A `cstring` a C library returned. The library owns those bytes: this wrapper
// never frees them, and the program frees them with whatever the library's own
// API says frees them.
Value tandem_ffi_cstring_view(void *p) {
    Foreign *o = foreign_alloc();
    o->p = (char *)p;
    o->owned = 0;
    return ptr_value(o);
}

// `cstr(s)`: a NUL-terminated copy of a Tandem string, owned by the caller
// until `cstrFree`. An embedded NUL is refused rather than truncated: a Tandem
// string may hold one, and a C string cannot, so the program is told instead of
// the bytes being silently cut at the first NUL.
Value tandem_ffi_cstring_new(Value s) {
    if (!is_str(s)) {
        tandem_panic("cstr() expects a string", 0, 0);
        return V_UNDEF;
    }
    Str *str = str_view(s);
    if (str->len != strlen(str->data)) {
        tandem_panic("cstr() refuses a string holding a NUL byte: a C string "
                     "ends there, so the call would read a shortened copy",
                     0, 0);
        return V_UNDEF;
    }
    Foreign *o = foreign_alloc();
    size_t len = str->len;
    char *buf = (char *)malloc(len + 1);
    if (!buf) {
        tandem_panic("out of memory copying a string for a C call", 0, 0);
        return V_UNDEF;
    }
    memcpy(buf, str->data, len);
    buf[len] = 0;
    o->p = buf;
    o->len = len;
    o->owned = 1;
    return ptr_value(o);
}

// `cstrFree(c)`: releases the buffer `cstr` allocated. Freeing a cstring a
// library returned is refused: the program does not own those bytes, and
// guessing at a free is how a double free gets written.
void tandem_ffi_cstring_free(Value c) {
    if (!is_foreign(c)) {
        tandem_panic("cstrFree() expects a cstring", 0, 0);
        return;
    }
    Foreign *o = (Foreign *)to_ptr(c);
    if (!o->p) return;
    if (!o->owned) {
        tandem_panic("cstrFree() refuses a cstring this program does not own: "
                     "the library that returned it decides when it is freed",
                     0, 0);
        return;
    }
    free(o->p);
    o->p = NULL;
    o->len = 0;
    o->owned = 0;
}

// `cstrText(c)`: the bytes up to the NUL as a Tandem string. A null cstring has
// no text and is refused rather than read.
Value tandem_ffi_cstring_text(Value c) {
    const char *p = tandem_ffi_cstring_ptr(c);
    if (!p) {
        tandem_panic("cstrText() on a null cstring: the call answered no text", 0, 0);
        return V_UNDEF;
    }
    return tandem_str_new(p, strlen(p));
}

// The address to hand to C. A value that is not a cstring is the compiler's
// mistake rather than the program's, and NULL keeps the call from dereferencing
// a number.
char *tandem_ffi_cstring_ptr(Value c) {
    if (!is_foreign(c)) return NULL;
    return (char *)((Foreign *)to_ptr(c))->p;
}

// A soname -> handle table. A library is opened once, and RTLD_GLOBAL so that a
// second library's own dependencies resolve through it the way they would if
// the first had been linked.
typedef struct {
    char *name;
    void *handle;
} OpenLibrary;

static OpenLibrary *open_libs = NULL;
static int nopen_libs = 0;
static int cap_open_libs = 0;

static void *open_named(const char *name) {
    for (int i = 0; i < nopen_libs; i++)
        if (strcmp(open_libs[i].name, name) == 0) return open_libs[i].handle;
    void *h = dlopen(name, RTLD_LAZY | RTLD_GLOBAL);
    if (!h) return NULL;
    if (nopen_libs == cap_open_libs) {
        cap_open_libs = cap_open_libs ? cap_open_libs * 2 : 8;
        open_libs = (OpenLibrary *)realloc(open_libs,
                                           sizeof(OpenLibrary) * (size_t)cap_open_libs);
    }
    // The name is a string constant in the program's module: it
    // outlives this table, so only the pointer is kept.
    open_libs[nopen_libs].name = (char *)name;
    open_libs[nopen_libs].handle = h;
    nopen_libs++;
    return h;
}

// The first call to an `extern load` function lands here: open the library and
// resolve the symbol, or say which of the two failed and where the program
// asked for it. A library that is not installed is a named error the program
// can catch, not an unresolved symbol at link time.
void tandem_ffi_bind(const char *lib, const char *sym, void **slot, int line, int col) {
    void *h = open_named(lib);
    if (!h) {
        const char *why = dlerror();
        char buf[512];
        snprintf(buf, sizeof buf, "cannot load the C library '%s': %s", lib,
                 why ? why : "not found");
        tandem_panic(buf, line, col);
        return;
    }
    void *p = dlsym(h, sym);
    if (!p) {
        char buf[512];
        snprintf(buf, sizeof buf, "the C library '%s' has no symbol '%s'", lib, sym);
        tandem_panic(buf, line, col);
        return;
    }
    *slot = p;
}

// ---- the builtins --------------------------------------------------------

Value tandem_b_cstr(Value self, int argc, Value a0, Value a1, Value a2,
                    Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return tandem_ffi_cstring_new(a0);
}

Value tandem_b_cstrfree(Value self, int argc, Value a0, Value a1, Value a2,
                        Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    tandem_ffi_cstring_free(a0);
    return V_UNDEF;
}

Value tandem_b_cstrtext(Value self, int argc, Value a0, Value a1, Value a2,
                        Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    return tandem_ffi_cstring_text(a0);
}
