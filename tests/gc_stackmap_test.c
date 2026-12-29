// GC stack map test: a collection started from a frame whose map names one
// live slot and leaves a second pointer unlisted must free the unlisted object
// and keep the listed one. Run with -fno-omit-frame-pointer.
//
//   gc_stackmap_test precise        map installed: dead object freed, live kept
//   gc_stackmap_test conservative   no map: both kept (the control)
//
// The driver tests/gc-stackmap.sh runs both modes in separate processes and
// compares live bytes, so only a map whose slot offset and return address are
// both right can pass.

#define _GNU_SOURCE
#include "../runtime/tandem.h"
#include "../runtime/gcmap.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void tandem_gc_start(void *stack_top);
void tandem_gc_collect(void);
double tandem_gc_live_bytes(void);

// coro.c owns these; this test stays on the main C stack.
Coro *tandem_current_coro = NULL;
void *tandem_scheduler_sp = NULL;

static TandemGcSite g_site;

// Called from the mapped frame. Its own C frame is conservatively scanned (no
// record names it); the frame above it is the one the map describes.
__attribute__((noinline)) static void collect_here(int precise) {
    uintptr_t ret = (uintptr_t)__builtin_return_address(0);
    if (precise) {
        g_site.call_pc = ret - 5; // the caller's call instruction
        tandem_gc_set_stack_maps(&g_site, sizeof g_site);
    } else {
        tandem_gc_set_stack_maps(NULL, 0);
    }
    tandem_gc_collect();
}

// Overwrite the frames the allocation calls used, so a stale copy of the dead
// pointer left by tandem_alloc cannot be found in a runtime frame by the
// conservative fallback scan.
__attribute__((noinline)) static void clobber_stack(void) {
    volatile char pad[32768];
    memset((void *)pad, 0, sizeof pad);
}

__attribute__((noinline)) static void run_frame(int precise) {
    char *volatile keep = (char *)tandem_alloc(128);
    char *volatile dead = (char *)tandem_alloc(256);
    memset(keep, 0x11, 128);
    memset(dead, 0x5a, 256);
    clobber_stack();

    memset(&g_site, 0, sizeof g_site);
    g_site.frame_size = 4096;
    g_site.slot_words = 1;
    g_site.version = TANDEM_GCMAP_VERSION;

    // Record the call's return address and the slot holding `keep`.
    __asm__ volatile("" ::: "memory");
    uintptr_t rbp = (uintptr_t)__builtin_frame_address(0);
    long off = (long)((char *)&keep - (char *)rbp);
    if (off < 0 && (-off) % 8 == 0) {
        uint32_t slot = (uint32_t)((-off) / 8);
        if (slot >= 1 && slot <= TANDEM_GCMAP_MAX_WORDS * 64u) {
            uint32_t idx = slot - 1u;
            g_site.slot_bits[idx / 64u] |= (uint64_t)1 << (idx % 64u);
        }
    }

    // Call the collector through a helper so the return address into this
    // frame is observable, and let the helper install the record before it
    // collects.
    collect_here(precise);
    // Must run after the collection or the compiler is free to drop the slot:
    volatile uintptr_t sink = (uintptr_t)keep ^ (uintptr_t)dead;
    (void)sink;
}

int main(int argc, char **argv) {
    int precise = argc > 1 && strcmp(argv[1], "precise") == 0;
    char stack_top;
    unsetenv("TANDEM_GC_OFF");
    tandem_gc_start(&stack_top);
    // First baseline collection settles the runtime's own roots.
    tandem_gc_collect();
    double base = tandem_gc_live_bytes();
    run_frame(precise);
    double after = tandem_gc_live_bytes();
    printf("base=%.0f after=%.0f delta=%.0f\n", base, after, after - base);
    return 0;
}
