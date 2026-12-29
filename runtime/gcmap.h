// Stack map format shared by the own x86-64 backend and the collector.
//
// compiler/x64_gc.c emits one record per collector safepoint (a call that can
// allocate or collect) into the ELF section `tandem_gc_maps`, with the strong
// labels `tandem_gc_maps_begin` and `tandem_gc_maps_end` bounding the array.
// runtime/core.c carries weak definitions of both labels as two separate
// empty arrays (no alias attribute, which clang refuses on Darwin): a program
// built by the LLVM path has no map section and its collector falls back to
// the conservative word scan unchanged, and ld64 on Darwin links the
// definitions where GNU ld accepts an undefined weak reference.
//
// A record names the address of the call instruction itself (`call_pc`), the
// function's frame size, and the set of eight-byte frame slots whose live
// values may hold a reference at that point. The collector walks the rbp
// chain: when a suspended frame's return address falls inside a recorded call
// (`call_pc <= ret_pc < call_pc + 15`, an x86-64 call encodes in at most 15
// bytes), only the listed slots of that frame are marked. A frame with no
// matching record -- a non-safepoint call, a runtime C frame, libc -- is
// scanned conservatively, so a missing record costs retention, never a live
// object.
//
// Slot numbering: bit i of `slot_bits` is the eight-byte slot at
// `rbp - 8 * (i + 1)`; slot 0 is the word just below rbp. Bits at or past
// `frame_size / 8` are ignored. `reg_mask` bit k (0..4) means the callee-saved
// register k (rbx, r12, r13, r14, r15) holds a live reference at the safepoint;
// the own backend spills every live reference into a frame slot before a
// safepoint, so it emits 0, and the field is reserved for the linear-scan
// allocator. When a bit is set, the collector reads the value from the same
// frame's prologue save slot at `rbp - 8 * (k + 1)`.
//
// Records are ordered by `call_pc`; the collector binary-searches them.

#ifndef TANDEM_GCMAP_H
#define TANDEM_GCMAP_H

#include <stdint.h>

#define TANDEM_GCMAP_VERSION 1u
#define TANDEM_GCMAP_MAX_WORDS 16u // 1024 slots, a 8 KiB frame
#define TANDEM_GCMAP_NREGS 5u      // rbx, r12, r13, r14, r15
#define TANDEM_GCMAP_CALL_MAX 15u  // longest x86-64 call instruction

typedef struct TandemGcSite {
    uint64_t call_pc;     // address of the safepoint call instruction
    uint64_t slot_bits[TANDEM_GCMAP_MAX_WORDS];
    uint32_t frame_size;  // bytes below rbp that belong to this frame
    uint32_t slot_words;  // words of slot_bits in use (1..TANDEM_GCMAP_MAX_WORDS)
    uint32_t reg_mask;    // TANDEM_GCMAP_NREGS bits
    uint32_t version;     // TANDEM_GCMAP_VERSION, so a stale emitter is rejected
} TandemGcSite;

#endif // TANDEM_GCMAP_H
