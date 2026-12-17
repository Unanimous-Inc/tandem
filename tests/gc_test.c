// Unit test for the collector's pointer test (`block_of` in runtime/core.c).
//
//   gc_test freed    an unrooted block is freed; a pointer into it does not resurrect it
//   gc_test rooted   a block something still points at survives every collection
//
// The collector is conservative, so a pointer into the middle of an object now
// counts as a reference and keeps the whole block alive: `String.prototype.split`
// walks `s->data` across the allocations of its own result and used to lose its
// source string mid-loop (issue #73, guarded end to end by
// tests/cases/900-string-split-under-gc-stress.tdm).
//
// The direction that can go wrong is the other one, and that is what this test
// covers: an address inside a block the sweep has already freed must resolve to
// nothing. Resolving it would mark memory the free list has handed out, which
// turns a late free into silent corruption. This case passes before the fix and
// must keep passing after it: it is the guard on the rule, not on the bug.
//
// Retention itself is not tested here. A C test cannot reliably remove every
// copy of the payload-start pointer from a conservative stack -- the runtime's
// own frames and the register snapshot leave stale copies that keep the block
// alive on their own -- so the positive direction is tested where it is
// observable: the stress case above, which fails 5/5 without the fix.
//
// The driver is tests/gc-tests.sh, which links the collector's translation units
// with --gc-sections and drops the runtime symbols this test does not reach.

#define _GNU_SOURCE
#include "../runtime/tandem.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The collector's entry points, normally called from generated code.
void tandem_gc_start(void *stack_top);

// coro.c owns these and owns main() as well; the collector reads them to know
// which stacks to scan. This test runs on the main C stack, so they keep the
// NULL values coro.c starts with, and the scan covers the one stack.
Coro *tandem_current_coro = NULL;
void *tandem_scheduler_sp = NULL;

static int failures;

static uintptr_t g_keep = 0, g_off = 0;

// Allocates the two blocks and leaves only a rootable pointer to the first in
// a global, and the second's address as an offset. `noinline` so the frame with
// both real pointers is gone before anything collects.
__attribute__((noinline)) static void mint(void) {
    char *keep = (char *)tandem_alloc(128);
    memset(keep, 0x11, 128);
    char *doomed = (char *)tandem_alloc(256);
    memset(doomed, 0x5a, 256);
    g_keep = (uintptr_t)keep;
    g_off = (uintptr_t)doomed - (uintptr_t)keep;
}

// Overwrite the stack the frames above used, so no stale copy of a pointer into
// the doomed block survives below the current stack pointer.
__attribute__((noinline)) static void clobber_stack(void) {
    volatile char pad[65536];
    memset((void *)pad, 0, sizeof pad);
}


// The direction worth being paranoid about: a block something still points at
// is never freed, however many collections run. `freed` alone could be passed
// by a collector that freed everything, so the pair pins both ends.
static int run_rooted(void) {
    char stack_top;
    unsetenv("TANDEM_GC_OFF");
    tandem_gc_start(&stack_top);

    uintptr_t held = 0;
    {
        char *p = (char *)tandem_alloc(256);
        memset(p, 0x5a, 256);
        held = (uintptr_t)p;
    }
    tandem_gc_add_root(&held);

    for (int i = 0; i < 3; i++) tandem_gc_collect();
    double live = tandem_gc_live_bytes();
    if (live < 256) {
        printf("FAIL  a rooted block was freed (live %g)\n", live);
        return 1;
    }
    printf("ok\n");
    return 0;
}

int main(int argc, char **argv) {
    const char *which = argc > 1 ? argv[1] : "";
    if (strcmp(which, "rooted") == 0) return run_rooted();
    if (strcmp(which, "freed") != 0) {
        printf("usage: gc_test freed|rooted\n");
        return 2;
    }

    char stack_top;
    unsetenv("TANDEM_GC_OFF"); // the test drives collection explicitly
    tandem_gc_start(&stack_top);

    // Two blocks, and the doomed one is addressed only by an offset from the
    // kept one. The address of the doomed block never enters a register or a
    // stack slot of this frame, which is the part the old shape could not
    // promise: a conservative collector honours a stale copy of a pointer
    // wherever it finds one, and whether the compiler leaves one in a
    // callee-saved register is a property of the build, not of the collector.
    // gc_collect marks the jmp_buf it hands setjmp, so a codegen change in the
    // collector can move a dead pointer into that snapshot legitimately.
    mint();
    clobber_stack();
    tandem_gc_add_root(&g_keep);

    tandem_gc_collect();
    double after_free = tandem_gc_live_bytes();
    if (after_free >= 384) {
        // The unrooted block survived a collection. Nothing here points at it
        // except an offset, so this is a real retention and the case fails.
        printf("FAIL  the unrooted block was retained (live %g)\n", after_free);
        return 1;
    }

    // A pointer into the block the sweep freed and invalidated must resolve to
    // nothing, so the live set stays at the kept block.
    uintptr_t stale = g_keep + g_off + 8;
    tandem_gc_add_root(&stale);
    tandem_gc_collect();

    double live = tandem_gc_live_bytes();
    if (live >= 384) {
        failures++;
        printf("FAIL  a pointer into a freed block resurrected it (live %g)\n", live);
    }

    if (failures) return 1;
    printf("ok\n");
    return 0;
}
