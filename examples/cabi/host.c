// The C host loads the Tandem C-ABI module with dlopen and calls its plain C
// exports. Every value is a C value: strings and slices are copied at the
// boundary and a returned buffer is released with the module's own free entry
// for its type (tdm_<module>_free_str / tdm_<module>_free_array).
#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { const char *ptr; size_t len; } tdm_str;
typedef struct { const void *ptr; size_t len; } tdm_slice;

typedef int32_t (*tdm_greet_cb_apply_0)(int32_t, tdm_str);

static int32_t cb_weighted(int32_t n, tdm_str s) {
    return n + (int32_t)s.len;
}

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
    int32_t (*greet_total)(tdm_slice) = (int32_t (*)(tdm_slice))sym(h, "tdm_greet_total");
    tdm_slice (*greet_doubled)(tdm_slice) =
        (tdm_slice (*)(tdm_slice))sym(h, "tdm_greet_doubled");
    tdm_str (*greet_echo)(tdm_str) = (tdm_str (*)(tdm_str))sym(h, "tdm_greet_echo");
    tdm_str (*greet_join)(tdm_str, tdm_str, tdm_str) =
        (tdm_str (*)(tdm_str, tdm_str, tdm_str))sym(h, "tdm_greet_join");
    tdm_str (*greet_blank)(void) = (tdm_str (*)(void))sym(h, "tdm_greet_blank");
    tdm_slice (*greet_scale)(tdm_slice, int32_t) =
        (tdm_slice (*)(tdm_slice, int32_t))sym(h, "tdm_greet_scale");
    int32_t (*greet_above)(tdm_slice, double) =
        (int32_t (*)(tdm_slice, double))sym(h, "tdm_greet_above");
    double (*greet_spread)(int32_t, int32_t, int32_t, int32_t, double, double) =
        (double (*)(int32_t, int32_t, int32_t, int32_t, double, double))sym(h,
                                                                             "tdm_greet_spread");
    int32_t (*greet_apply)(tdm_greet_cb_apply_0, int32_t) =
        (int32_t (*)(tdm_greet_cb_apply_0, int32_t))sym(h, "tdm_greet_apply");
    void (*greet_keep)(tdm_greet_cb_apply_0) =
        (void (*)(tdm_greet_cb_apply_0))sym(h, "tdm_greet_keep");
    int32_t (*greet_use_saved)(int32_t) =
        (int32_t (*)(int32_t))sym(h, "tdm_greet_useSaved");
    int (*greet_init)(void) = (int (*)(void))sym(h, "tdm_greet_init");
    void (*greet_free_str)(tdm_str) = (void (*)(tdm_str))sym(h, "tdm_greet_free_str");
    void (*greet_free_array)(tdm_slice) = (void (*)(tdm_slice))sym(h, "tdm_greet_free_array");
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
    greet_free_str(out);

    // Round trip 1: a string parameter is copied in, and the returned string is
    // an owned buffer we release through the module's own free_str entry.
    char text[11] = "round trip";
    tdm_str echoed = greet_echo((tdm_str){ text, 10 });
    text[0] = 'X';
    printf("echo=%.*s\n", (int)echoed.len, echoed.ptr);
    greet_free_str(echoed);

    tdm_str joined = greet_join((tdm_str){ "a", 1 }, (tdm_str){ "b", 1 },
                                (tdm_str){ "-", 1 });
    printf("join=%.*s\n", (int)joined.len, joined.ptr);
    greet_free_str(joined);

    tdm_str nothing = greet_blank();
    printf("blank_len=%d\n", (int)nothing.len);
    greet_free_str(nothing);

    tdm_str bad = greet_check(false);
    printf("check_error=%.*s\n", (int)bad.len, bad.ptr);
    printf("last_error=%s\n", greet_last_error());
    greet_free_str(bad);

    int32_t xs[4] = {1, 2, 3, 4};
    tdm_slice sl = { xs, 4 };
    printf("total=%d\n", greet_total(sl));
    tdm_slice d = greet_doubled(sl);
    const int32_t *dp = (const int32_t *)d.ptr;
    printf("doubled=%d,%d,%d,%d\n", dp[0], dp[1], dp[2], dp[3]);
    greet_free_array(d);

    // Round trip 2: a numeric array goes in as pointer+length and is copied at
    // the boundary; the module cannot touch our buffer, and the result is freed
    // through free_array.
    tdm_slice scaled = greet_scale(sl, 3);
    const int32_t *sp = (const int32_t *)scaled.ptr;
    printf("scaled=%d,%d,%d,%d\n", sp[0], sp[1], sp[2], sp[3]);
    greet_free_array(scaled);
    printf("input_after=%d,%d,%d,%d\n", xs[0], xs[1], xs[2], xs[3]);

    double fs[3] = {1.5, 2.5, 0.5};
    tdm_slice fsl = { fs, 3 };
    printf("above=%d\n", greet_above(fsl, 1.0));
    printf("spread=%.2f\n", greet_spread(1, 2, 3, 4, 0.125, 0.25));

    // Callback round trip: the module calls our function during the call and
    // honors its return value; the pointer is not kept past the call.
    printf("callback=%d\n", greet_apply(cb_weighted, 3));
    printf("callback_error=%s\n",
           greet_last_error() ? greet_last_error() : "none");
    printf("null_callback_ret=%d\n", greet_apply(NULL, 2));
    printf("null_callback_error=%s\n", greet_last_error());
    greet_keep(cb_weighted);
    printf("kept_call=%d\n", greet_use_saved(1));
    printf("kept_error=%s\n", greet_last_error());

    dlclose(h);
    return 0;
}
