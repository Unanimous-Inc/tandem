// Driver for the closure calling-convention test: builds an Fn object by hand
// and calls the emitted `probe`, whose closure body is the C function below.
//
//   cc -std=c11 -I runtime tests/x64-closure-run.c out.s -o closure-run
//   ./closure-run

#include "layout.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// The Fn layout in runtime/tandem.h and runtime/layout.h must agree: the
// emitted code reads the code pointer at OFF_FN_CODE and the closure body's
// cells at OFF_FN_CELLS.
typedef struct {
    uint32_t tag;
    uint32_t size;
    uint32_t nparams;
    uint32_t flags;
    void *code;
    uint32_t ncells;
    uint32_t min_args;
    uint32_t max_args;
    uint32_t length;
} FnProbe;

_Static_assert(offsetof(FnProbe, nparams) == OFF_FN_NPARAMS, "Fn.nparams");
_Static_assert(offsetof(FnProbe, flags) == OFF_FN_FLAGS, "Fn.flags");
_Static_assert(offsetof(FnProbe, code) == OFF_FN_CODE, "Fn.code");
_Static_assert(offsetof(FnProbe, ncells) == OFF_FN_NCELLS, "Fn.ncells");
_Static_assert(offsetof(FnProbe, min_args) == OFF_FN_MIN_ARGS, "Fn.min_args");
_Static_assert(offsetof(FnProbe, max_args) == OFF_FN_MAX_ARGS, "Fn.max_args");
_Static_assert(offsetof(FnProbe, length) == OFF_FN_LENGTH, "Fn.length");
_Static_assert(sizeof(FnProbe) == OFF_FN_CELLS, "Fn header is OFF_FN_CELLS bytes");

static uint64_t seen_self;

// The closure body, in the closure calling convention: self, argc, a0..a5.
static int64_t closure_body(int64_t self, int32_t argc, int64_t a0, int64_t a1,
                            int64_t a2, int64_t a3, int64_t a4, int64_t a5) {
    seen_self = (uint64_t)self;
    if (argc != 7) return -1;
    if (a0 != 1 || a1 != 2 || a2 != 3 || a3 != 4 || a4 != 5 || a5 != 6) return -2;
    return a0 * 1 + a1 * 2 + a2 * 3 + a3 * 4 + a4 * 5 + a5 * 6 + argc;
}

extern int64_t probe(void *env);

int main(void) {
    FnProbe fn;
    memset(&fn, 0, sizeof fn);
    fn.tag = 4; // T_FN
    fn.size = (uint32_t)sizeof fn;
    fn.nparams = 8;
    fn.flags = 0;
    fn.code = (void *)closure_body;
    fn.ncells = 0;

    int64_t got = probe(&fn);
    uint64_t tagged = 0x7FFA000000000000ULL | (uint64_t)(uintptr_t)&fn;
    if (got != 98) {
        fprintf(stderr, "closure call returned %lld, want 98\n", (long long)got);
        return 1;
    }
    if (seen_self != tagged) {
        fprintf(stderr, "the body saw self %llx, want the tagged closure %llx\n",
                (unsigned long long)seen_self, (unsigned long long)tagged);
        return 1;
    }
    printf("closure call ok\n");
    return 0;
}
