// The C host loads the Tandem C-ABI module with dlopen and calls its plain C
// exports. Every value is a C value: strings and slices are copied at the
// boundary and a returned buffer is released with the module's own free entry.
#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { const char *ptr; size_t len; } tdm_str;
typedef struct { const void *ptr; size_t len; } tdm_i32_slice;

static void *sym(void *h, const char *name) {
    void *p = dlsym(h, name);
    if (!p) {
        fprintf(stderr, "missing symbol %s\n", name);
        exit(1);
    }
    return p;
}

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "./libgreet.so";
    void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        fprintf(stderr, "dlopen: %s\n", dlerror());
        return 1;
    }
    int32_t (*greet_add)(int32_t, int32_t) =
        (int32_t (*)(int32_t, int32_t))sym(h, "tdm_greet_add");
    double (*greet_half)(double) = (double (*)(double))sym(h, "tdm_greet_half");
    _Bool (*greet_negate)(_Bool) = (_Bool (*)(_Bool))sym(h, "tdm_greet_negate");
    uint32_t (*greet_samechar)(uint32_t) =
        (uint32_t (*)(uint32_t))sym(h, "tdm_greet_samechar");
    tdm_str (*greet_hello)(tdm_str) = (tdm_str (*)(tdm_str))sym(h, "tdm_greet_hello");
    tdm_str (*greet_check)(_Bool) = (tdm_str (*)(_Bool))sym(h, "tdm_greet_check");
    int32_t (*greet_total)(tdm_i32_slice) =
        (int32_t (*)(tdm_i32_slice))sym(h, "tdm_greet_total");
    tdm_i32_slice (*greet_doubled)(tdm_i32_slice) =
        (tdm_i32_slice (*)(tdm_i32_slice))sym(h, "tdm_greet_doubled");
    int (*greet_init)(void) = (int (*)(void))sym(h, "tdm_greet_init");
    void (*greet_free)(void *) = (void (*)(void *))sym(h, "tdm_greet_free");
    const char *(*greet_last_error)(void) =
        (const char *(*)(void))sym(h, "tdm_greet_last_error");

    if (greet_init() != 0) {
        fprintf(stderr, "init: %s\n", greet_last_error());
        return 1;
    }

    printf("add=%d\n", greet_add(2, 3));
    printf("half=%.1f\n", greet_half(5.0));
    printf("negate=%d\n", greet_negate(false) ? 1 : 0);
    printf("char=U+%04X\n", (unsigned)greet_samechar(0x00E9));

    char name[6] = "world";
    tdm_str in = { name, 5 };
    tdm_str out = greet_hello(in);
    // The argument was borrowed for the call; mutating our buffer afterwards
    // must not change the module's returned copy.
    name[0] = 'X';
    printf("hello=%.*s\n", (int)out.len, out.ptr);
    printf("error_after_ok=%s\n", greet_last_error() ? greet_last_error() : "none");
    greet_free((void *)out.ptr);

    tdm_str bad = greet_check(false);
    printf("check_error=%.*s\n", (int)bad.len, bad.ptr);
    printf("last_error=%s\n", greet_last_error());
    greet_free((void *)bad.ptr);

    int32_t xs[4] = {1, 2, 3, 4};
    tdm_i32_slice sl = { xs, 4 };
    printf("total=%d\n", greet_total(sl));
    tdm_i32_slice d = greet_doubled(sl);
    const int32_t *dp = (const int32_t *)d.ptr;
    printf("doubled=%d,%d,%d,%d\n", dp[0], dp[1], dp[2], dp[3]);
    greet_free((void *)d.ptr);

    dlclose(h);
    return 0;
}
