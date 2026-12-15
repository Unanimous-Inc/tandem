// Unit test for the collector's pointer test (`block_of` in runtime/core.c).
//
//   gc_test freed    a pointer into an already-freed block does not resurrect it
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

int main(int argc, char **argv) {
    const char *which = argc > 1 ? argv[1] : "";
    if (strcmp(which, "freed") != 0) {
        printf("usage: gc_test freed\n");
        return 2;
    }

    char stack_top;
    unsetenv("TANDEM_GC_OFF"); // the test drives collection explicitly
    tandem_gc_start(&stack_top);

    // One block, no root: the collection below frees it.
    uintptr_t interior = 0;
    {
        char *p = (char *)tandem_alloc(256);
        memset(p, 0x5a, 256);
        interior = (uintptr_t)p + 8;
    }
    tandem_gc_collect();
    double after_free = tandem_gc_live_bytes();
    if (after_free >= 256) {
        // Something this test did not intend retained the block, so the second
        // half cannot be judged. Say so instead of passing on a bad setup.
        printf("FAIL  the unrooted block was retained (live %g)\n", after_free);
        return 1;
    }

    // Root the stale pointer: it addresses a block that the sweep freed and
    // invalidated. It must resolve to nothing, so the live set stays empty.
    tandem_gc_add_root(&interior);
    tandem_gc_collect();
    double live = tandem_gc_live_bytes();
    if (live >= 256) {
        failures++;
        printf("FAIL  a pointer into a freed block resurrected it (live %g)\n", live);
    }

    if (failures) return 1;
    printf("ok\n");
    return 0;
}
