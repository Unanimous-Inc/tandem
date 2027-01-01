// Tandem runtime core: values, memory, strings, arrays, closures, calls,
// The cost of two character codes differing, indexed by their exclusive-or:
// zero for an equal pair, one for any other. Generated code reads this table
// for an edit-distance cell so the weight stays a load instead of a branch
// (see emit_str_char_eq in compiler/irgen.c).
double tandem_char_cost[256] = {[1 ... 255] = 1.0};

// run-time type checks, errors and formatting.

#define _GNU_SOURCE
#include "tandem.h"
#include "gcmap.h"
#include "unicode_tables.h"
#include "numfmt.h"

#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <assert.h>
#include <unistd.h>
#if !defined(__wasm__)
#include <setjmp.h>
#endif
#include <limits.h>
#if !defined(__wasm__)
#include <sys/mman.h>
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

// ---- arena allocator and garbage collector ------------------------------
//
// Allocation is a bump allocator over large mmap'd chunks, as before: each
// allocation is preceded by a 16-byte block header. On top of that runs a
// conservative mark-sweep collector: roots are the generated module's globals
// (registered at start-up), the runtime's own static state, and the C stacks
// of the program and of every coroutine, scanned word by word - a word that
// looks like a heap pointer keeps its target alive. It never frees a live
// object, though it may keep a dead one; that is the price of not requiring
// the compiler to describe its stack maps. Freed blocks go on a free list and
// are reused, so a program that allocates in a long loop stays flat.

typedef struct Chunk {
    struct Chunk *next;
    char *base;
    size_t size;
    size_t used;
    // One bit per eight-byte slot of the chunk, set where a block header
    // begins. It is what lets block_of find the block holding an interior
    // pointer without walking every block in front of it.
    uint64_t *starts;
    size_t start_words;
    // Payload bytes a sweep found live in this chunk, and (on wasm) the chunk
    // list's reuse link. A chunk with none live is detached and reused for the
    // next bump allocation instead of growing linear memory again.
    size_t live;
} Chunk;

// Every allocation starts with one of these; the payload follows.
typedef struct Block {
    uint32_t size;  // payload bytes, multiple of 8
    uint32_t mark;  // 1 while marked
    uint32_t magic; // BLOCK_MAGIC ^ size: validates a candidate pointer
    uint32_t kind;  // BLOCK_KIND_*: what the payload is, when the collector acts on it
} Block;

#define BLOCK_MAGIC 0x7A11D0C5u

// A payload's first word is not a type. Object property slot tables, Value
// buffers and string bytes all share the arena with the blocks that do begin
// with an Obj header, so a data block whose first four bytes happen to equal a
// tag value reads as an object of that type: a 64-byte object map whose slot 0
// holds key index 5 reads as T_CORO, and the collector then scans a coroutine
// stack that was never there. What the collector may act on is therefore
// recorded where only the allocator writes it. Coroutine blocks are the only
// kind that exists today, because a coroutine stack is the only payload the
// collector reads past its words.
#define BLOCK_KIND_BYTES 0
#define BLOCK_KIND_CORO 1
// A Value buffer whose every element is a number. A number is never a pointer,
// so the collector does not scan such a payload at all -- see drain_marks. The
// flag lives on the data block, which is the block the marker walks, and it is
// cleared by every write that can put something else there.
#define BLOCK_KIND_NUMBERS 2
// A Value buffer whose every element written so far is a string. It says
// nothing the collector needs -- such a payload is scanned like any other --
// but a join can read it once and copy without asking each element what it is,
// which is worth 5 instructions a piece. The flag lives on the data block for
// the same reason NUMBERS does: it is written by the allocator's own paths and
// cleared by every write that could put something else there, so a path that
// forgets to maintain it makes an array slow rather than wrong. Only a buffer
// that is `BLOCK_KIND_STRINGS` at the moment of the read is trusted, and every
// element of it was written through `array_payload_write`.
#define BLOCK_KIND_STRINGS 3
// A payload the collector does not scan because it holds no pointer: a string's
// header and bytes, and a Map's index slots. Every live key in a million-entry
// Map is a string block of its own, and walking the words of those blocks was
// most of what a collection cost on the map-set row; the index slots hold two
// 32-bit fields and nothing else. A block is named this only where the payload
// is known pointer-free for its whole life, and marking still marks the block
// itself -- it is the walk of the words that is skipped.
#define BLOCK_KIND_ATOM 4

typedef struct FreeBlock {
    struct FreeBlock *next;
} FreeBlock;

// Freed blocks are segregated by size class. A collection under
// TANDEM_GC_STRESS frees a huge number of tiny blocks; one linear free list
// made every following allocation walk all of them. With classes, a request
// starts at the first class that can hold it.
#define GC_SIZE_CLASSES 32
static FreeBlock *free_lists[GC_SIZE_CLASSES];
// Which of those lists are not empty. A small request that misses its exact
// bin has to look in the classes too, and without this it probes every class
// from the cutover to 31 one empty list at a time -- 25 loads on a hot path.
static uint32_t free_class_mask = 0;

// A class covers a range of sizes, so a request for the largest size in a
// class had to walk every block at the smallest size in that class before it
// could fall through: a 64-byte allocation over a list of 48-byte blocks,
// thousands of nodes long, on the path every `await` takes. Small blocks are
// therefore binned by their exact size, which makes a hit one index lookup
// and a miss one empty check, and the classes stay for the large sizes where
// a list can hold blocks of many sizes.
#define GC_EXACT_MAX 1024
#define GC_EXACT_BINS (GC_EXACT_MAX / 8 + 1)
static FreeBlock *free_exact[GC_EXACT_BINS];

// The smallest class whose edge (16, 32, 64, ...) holds `size`. This runs on
// every allocation and every free, so it is one bit-scan rather than a loop of
// up to thirty-one shifts; the answer is identical, and the equivalence is
// checked for every size up to 200,000 in the verification that added it.
static int gc_size_class(size_t size) {
    if (size <= 16) return 0;
    int c = (int)(64 - __builtin_clzll((unsigned long long)(size - 1))) - 4;
    if (c < 0) return 0;
    if (c > GC_SIZE_CLASSES - 1) return GC_SIZE_CLASSES - 1;
    return c;
}

static void free_push(Block *b) {
    FreeBlock *fb = (FreeBlock *)((char *)b + sizeof(Block));
    if (b->size <= GC_EXACT_MAX) {
        size_t bin = b->size / 8;
        assert(bin < GC_EXACT_BINS);
        fb->next = free_exact[bin];
        free_exact[bin] = fb;
    } else {
        int c = gc_size_class(b->size);
        fb->next = free_lists[c];
        free_lists[c] = fb;
        free_class_mask |= (uint32_t)1 << c;
    }
}

static Chunk *chunks = NULL;
static char *arena_ptr = NULL;
static char *arena_end = NULL;
#if defined(__wasm__)
// Chunks whose blocks were all swept: detached from the arena so the next
// bump allocation reuses their memory instead of growing linear memory.
static Chunk *spare_chunks = NULL;
static size_t spare_count = 0;
static size_t wasm_chunks_mapped = 0;
static size_t wasm_chunks_released = 0;
#define WASM_MAX_SPARES 4
static void wasm_recycle_chunks(void);
#endif

#define TANDEM_ARENA_LIMIT_DEFAULT (1u << 30)
#define TANDEM_ARENA_CHUNK_DEFAULT (64u << 20)

static size_t arena_total = 0;
static size_t arena_limit = 0;

// The allocator's total budget. A chunk is 64 MiB, or whatever is left of the
// budget when that is smaller; the environment override is for tests and
// embedders that need a tighter box than the default.
static __attribute__((noinline)) size_t arena_limit_bytes(void) {
    if (arena_limit) return arena_limit;
    size_t limit = TANDEM_ARENA_LIMIT_DEFAULT;
    const char *env = getenv("TANDEM_ARENA_LIMIT");
    if (env && *env) {
        char *end = NULL;
        unsigned long long v = strtoull(env, &end, 10);
        if (end != env && v > 0 && v <= (unsigned long long)SIZE_MAX) limit = (size_t)v;
    }
    return arena_limit = limit;
}

static __attribute__((noinline, noreturn)) void arena_limit_oom(void) {
    fprintf(stderr, "Tandem: out of memory: arena limit reached (%zu bytes)\n",
            arena_limit_bytes());
    exit(1);
}

static bool gc_enabled = false;
static bool gc_running = false;
static bool gc_stress = false;
static size_t gc_stress_threshold = 0;
static size_t gc_allocated = 0; // bytes since the last collection
// wasm32 keeps a small, quickly reached threshold: a playground program's
// whole heap is small, and a loop that allocates should collect long before
// the page's memory moves.
#if defined(__wasm__)
#define GC_MIN_THRESHOLD (256u << 10)
#else
#define GC_MIN_THRESHOLD (32u << 20)
#endif
static size_t gc_threshold = GC_MIN_THRESHOLD;
static size_t gc_live = 0;

// What the allocator and the collector have done so far, so a program can say
// where its time and memory went instead of guessing. Every counter is a plain
// increment on a path that already touches the same cache line, and nothing
// reads them unless a program asks.
static size_t stat_alloc_calls = 0; // calls to tandem_alloc
static size_t stat_alloc_bytes = 0; // payload bytes handed out, all time
static size_t stat_gc_runs = 0;
static size_t stat_gc_freed_bytes = 0; // payload bytes reclaimed by sweeps
size_t stat_objmaps = 0;           // plain object maps created
static size_t stat_live_peak = 0;
// What the interior-pointer lookup did: how often it ran, and how many bitmap
// words those lookups read. Counted only under TANDEM_GC_STRESS, where the
// collector runs on every allocation and the lookup is the thing being
// measured; `memory.stats()` reports both.
static size_t stat_block_lookups = 0;
static size_t stat_block_scan = 0;
static Block **mark_stack = NULL;
static size_t mark_len = 0, mark_cap = 0;
// The span every chunk's payload could fall in. A word outside it cannot be a
// pointer into the arena, so marking can reject it with two compares instead of
// a call that has to look through the chunk list to say no. Chunks are never
// freed, so this only ever grows.
static uintptr_t arena_low = UINTPTR_MAX, arena_high = 0, arena_span = 1;

// ---- roots ---------------------------------------------------------------

typedef struct {
    void *base;
    size_t words;
} RootRange;

typedef struct {
    void (*fn)(void);
} RootFn;

static RootRange *root_ranges = NULL;
static int nroot_ranges = 0, cap_root_ranges = 0;
static RootFn *root_fns = NULL;
static int nroot_fns = 0, cap_root_fns = 0;
static char *stack_high = NULL; // approximate top of the main C stack

// Absolute path of the running executable, or false when it cannot be read.
// Linux exposes it through /proc; Darwin through _NSGetExecutablePath. The
// runtime owns this so a produced program carries its own definition: the
// compiler's copy lives in tandem itself, never in the program it builds.
bool tandem_exe_path(char *buf, size_t cap) {
    if (!buf || cap == 0) return false;
#ifdef __APPLE__
    uint32_t size = (uint32_t)cap;
    if (_NSGetExecutablePath(buf, &size) != 0) return false;
    buf[cap - 1] = 0;
    return true;
#elif defined(__wasm__)
    (void)buf;
    (void)cap;
    return false;
#else
    ssize_t n = readlink("/proc/self/exe", buf, cap - 1);
    if (n <= 0) return false;
    buf[n] = 0;
    return true;
#endif
}

// ---- precise stack maps --------------------------------------------------

// The own backend emits a TandemGcSite array into the `tandem_gc_maps`
// section and delimits it with tandem_gc_maps_begin/end (gcmap.h). The weak
// definitions below let a program built by the LLVM path (or any program with
// no maps) link unchanged, and the own backend's strong labels replace them.
// Definitions, not undefined weak references: ld64 on Darwin refuses the
// latter at link time. They are two separate empty arrays (no alias attribute,
// which clang refuses on Darwin); gc_collect checks the leading record before
// it trusts a non-zero span between them.
const TandemGcSite tandem_gc_maps_begin[1] __attribute__((weak)) = {{0}};
const TandemGcSite tandem_gc_maps_end[1] __attribute__((weak)) = {{0}};
static const TandemGcSite *stack_sites = NULL;
static size_t nstack_sites = 0;

// Installs a table for this process. Used by the C tests; the linker's
// `tandem_gc_maps` section is picked up lazily when no table was set.
void tandem_gc_set_stack_maps(const void *table, size_t bytes) {
    if (!table || bytes < sizeof(TandemGcSite)) {
        stack_sites = NULL;
        nstack_sites = 0;
        return;
    }
    stack_sites = (const TandemGcSite *)table;
    nstack_sites = bytes / sizeof(TandemGcSite);
}

void tandem_gc_add_root_range(void *base, size_t words) {
    if (nroot_ranges == cap_root_ranges) {
        cap_root_ranges = cap_root_ranges ? cap_root_ranges * 2 : 8;
        root_ranges = (RootRange *)realloc(
            root_ranges, (size_t)cap_root_ranges * sizeof(RootRange));
    }
    root_ranges[nroot_ranges].base = base;
    root_ranges[nroot_ranges].words = words;
    nroot_ranges++;
}

void tandem_gc_add_root(void *slot) { tandem_gc_add_root_range(slot, 1); }

void tandem_gc_add_root_fn(void (*fn)(void)) {
    if (nroot_fns == cap_root_fns) {
        cap_root_fns = cap_root_fns ? cap_root_fns * 2 : 8;
        root_fns = (RootFn *)realloc(root_fns, (size_t)cap_root_fns * sizeof(RootFn));
    }
    root_fns[nroot_fns++].fn = fn;
}

// ---- marking -------------------------------------------------------------

static size_t chunk_used(Chunk *c) {
    return c == chunks ? (size_t)(arena_ptr - c->base) : c->used;
}

static Chunk *chunk_holding(const char *p) {
    for (Chunk *c = chunks; c; c = c->next)
        if (p >= c->base && p < c->base + c->size) return c;
    return NULL;
}

// Records that a block header begins at `q`. Bits are never cleared: a block
// start outlives the block, and the header's magic word decides liveness when
// the slot is looked up, so a freed slot costs one wasted check and never a
// wrong block.
//
// That holds because this allocator never merges neighbouring free blocks: a
// freed block is reused at its own start or split, and both halves of a split
// begin a block, so no dead start is ever left inside a live block where a
// lookup would stop on it first. Coalescing would break the invariant and
// silently resurrect the bug this index exists to fix.
static void note_block_start(Chunk *c, const char *q) {
    if (!c || !c->starts) return;
    size_t slot = (size_t)(q - c->base) / 8u;
    if (slot / 64u >= c->start_words) return;
    c->starts[slot / 64u] |= (uint64_t)1 << (slot % 64u);
}

// The header of the block that `p` points into, or NULL when `p` does not
// address a live block. The magic word makes a random stack value unlikely to
// validate as a header.
//
// `p` need not be a payload start. Conservative roots include any pointer into
// a payload, and C code in this runtime holds those routinely: `str->data`,
// `arr->data + i`, a formatted buffer plus an offset. When such a pointer is
// the only reference to an object -- `String.prototype.split` walking `s->data`
// across the allocations of its own result is the case that found this -- a
// lookup that only accepts payload starts reports the object as unreachable and
// the sweep frees it under the loop still reading it. So an address inside a
// block resolves to that block, exactly as a payload start does.
static Block *block_of(uintptr_t p) {
    for (Chunk *c = chunks; c; c = c->next) {
        uintptr_t base = (uintptr_t)c->base;
        uintptr_t end = base + chunk_used(c);
        if (p < base + sizeof(Block) || p >= end) continue;
        Block *b = (Block *)(p - sizeof(Block));
        if (b->magic == (BLOCK_MAGIC ^ b->size)) {
            if (b->size == 0 || (b->size & 7u) || p + b->size > end) return NULL;
            return b;
        }
        // Not a payload start. No live block begins inside another, so the
        // nearest recorded start at or below the one this block could have --
        // p minus the header -- is the block that holds p, and a start that is
        // no longer live is rejected by its magic word below. The bitmap is
        // searched a whole word at a time, so a lookup costs the distance to
        // that start in 512-byte words, not the number of blocks in front of
        // it: walking the chunk block by block charged every interior pointer
        // for the whole chunk under TANDEM_GC_STRESS, which collects on every
        // allocation.
        if (!c->starts) return NULL;
        size_t slot = (size_t)(p - base) / 8u - sizeof(Block) / 8u;
        size_t widest = slot / 64u, w = widest;
        uint64_t word = c->starts[w] &
                        (slot % 64u == 63u ? ~(uint64_t)0
                                           : ((uint64_t)1 << (slot % 64u + 1u)) - 1u);
        while (word == 0 && w > 0) word = c->starts[--w];
        if (gc_stress) {
            stat_block_lookups++;
            stat_block_scan += widest - w + 1;
        }
        if (word == 0) return NULL;
        char *start = c->base + ((w * 64u + (size_t)(63 - __builtin_clzll(word))) * 8u);
        Block *cb = (Block *)start;
        // Inside a block: live keeps the whole object, freed keeps nothing, and
        // marking a freed block would be a use of memory the free list may
        // already have handed out.
        if (cb->magic != (BLOCK_MAGIC ^ cb->size)) return NULL;
        if (cb->size == 0 || (cb->size & 7u)) return NULL;
        if (p >= (uintptr_t)start + sizeof(Block) + cb->size) return NULL;
        return cb;
    }
    return NULL;
}

static void mark_block(Block *b) {
    if (b->mark) return;
    b->mark = 1;
    if (mark_len == mark_cap) {
        mark_cap = mark_cap ? mark_cap * 2 : 1024;
        mark_stack = (Block **)realloc(mark_stack, mark_cap * sizeof(Block *));
    }
    mark_stack[mark_len++] = b;
}

static void mark_raw(uintptr_t p) {
    Block *b = block_of(p);
    if (b) mark_block(b);
}

// A stack or heap word: a tagged Value (top 16 bits 0x7FFA) or a raw pointer
// to a payload (C locals hold untagged pointers too).
//
// Most words are neither. An array of numbers is eight bytes of IEEE-754 per
// element and every one of them is offered here: scanning a 64 MB matrix cost
// 38 instructions per word, nearly all of it spent saying no, because `block_of`
// resolves an address by walking the chunk list and a value like 2048.0 lives at
// 0x40A0_0000_0000_0000, nowhere near an mmap.
//
// So a word is only offered to `block_of` when it lies inside the span the
// chunks cover: one subtract and one compare reject a number. The test cannot
// change what is marked, because `block_of` resolves nothing outside that span
// either, and the span itself is stable, because a chunk is never freed.
static void mark_word(uintptr_t w) {
    if (w - arena_low < arena_span) {
        mark_raw(w);
        return;
    }
    uintptr_t p = w & MASK48;
    if (p != w && p - arena_low < arena_span) mark_raw(p);
}

// Names a block whose payload holds no pointer, so the mark walk skips its
// words. The marking still marks the block; only the walk of its payload is
// what is saved, so a block named here may be a string or a table of numbers,
// and nothing else.
void tandem_gc_block_is_atom(void *payload) {
    ((Block *)payload - 1)->kind = BLOCK_KIND_ATOM;
}

void tandem_gc_mark(Value v) {
    if (is_ptr(v)) mark_raw((uintptr_t)to_ptr(v));
}

static void scan_stack_range(char *low, char *high) {
    if (!low || !high || low >= high) return;
#if defined(__wasm__)
    // wasm32 pointers and uintptr_t are four bytes. A tagged Value stored on
    // the stack still has its pointer in the low half (little-endian), so a
    // four-byte stride finds both raw pointers and tagged values.
    uintptr_t lo = ((uintptr_t)low + 3u) & ~(uintptr_t)3u;
    for (char *p = (char *)lo; p + 4 <= high; p += 4) {
        uint32_t w;
        memcpy(&w, p, 4);
        mark_word(w);
    }
#else
    uintptr_t lo = ((uintptr_t)low + 7u) & ~(uintptr_t)7u;
    for (char *p = (char *)lo; p + 8 <= high; p += 8) {
        uintptr_t w;
        memcpy(&w, p, 8);
        mark_word(w);
    }
#endif
}

// ---- precise frame scanning ----------------------------------------------

// The site whose call contains `ret_pc`, if any. Records are sorted by
// call_pc; an x86-64 call instruction is at most TANDEM_GCMAP_CALL_MAX bytes.
static const TandemGcSite *gcmap_find_site(uintptr_t ret_pc) {
    if (!stack_sites || !nstack_sites) return NULL;
    size_t lo = 0, hi = nstack_sites;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        if (stack_sites[mid].call_pc <= ret_pc) lo = mid + 1u;
        else hi = mid;
    }
    if (lo == 0) return NULL;
    const TandemGcSite *s = &stack_sites[lo - 1u];
    if (ret_pc - s->call_pc >= TANDEM_GCMAP_CALL_MAX) return NULL;
    if (s->version != TANDEM_GCMAP_VERSION) return NULL;
    if (s->slot_words == 0 || s->slot_words > TANDEM_GCMAP_MAX_WORDS) return NULL;
    return s;
}

// Marks the slots a site names in the frame whose rbp is `rbp`. Slot i is
// rbp - 8*(i+1); a bit past the frame or in the reserved tail is ignored.
static void gcmap_mark_frame(const TandemGcSite *s, const char *rbp) {
    uint32_t max_slots = s->frame_size / 8u;
    uint32_t words = s->slot_words;
    if (words > TANDEM_GCMAP_MAX_WORDS) words = TANDEM_GCMAP_MAX_WORDS;
    for (uint32_t w = 0; w < words; w++) {
        uint64_t word = s->slot_bits[w];
        while (word) {
            unsigned b = (unsigned)__builtin_ctzll(word);
            word &= word - 1u;
            uint32_t slot = w * 64u + b;
            if (slot >= max_slots) continue;
            uintptr_t v;
            memcpy(&v, rbp - 8 * (size_t)(slot + 1u), sizeof v);
            mark_word(v);
        }
    }
    uint32_t regs = s->reg_mask & ((1u << TANDEM_GCMAP_NREGS) - 1u);
    while (regs) {
        unsigned k = (unsigned)__builtin_ctz(regs);
        regs &= regs - 1u;
        uintptr_t v;
        memcpy(&v, rbp - 8 * (size_t)(k + 1u), sizeof v);
        mark_word(v);
    }
}

// Walks the rbp chain from the collector's own frame toward `top`. Each region
// [rbp, parent) is the local area of the frame whose return address is
// [rbp+8]; a safepoint record for that return address marks only its listed
// slots, and every other region falls back to the conservative word scan.
#if !defined(__wasm__)
static void scan_stack_with_maps(char *top) {
    char here;
    char *rbp = (char *)__builtin_frame_address(0);
    if (rbp > &here) scan_stack_range(&here, rbp);
    while (rbp && rbp < top) {
        char *parent;
        uintptr_t ret;
        memcpy(&parent, rbp, sizeof parent);
        memcpy(&ret, rbp + 8, sizeof ret);
        if (!parent || parent <= rbp || parent > top) {
            scan_stack_range(rbp, top);
            break;
        }
        const TandemGcSite *s = gcmap_find_site(ret);
        if (s) gcmap_mark_frame(s, parent);
        else scan_stack_range(rbp, parent);
        rbp = parent;
    }
}
#endif

// Drains the mark stack: scans every marked block's words, and the saved
// stack of every marked coroutine.
static void drain_marks(void) {
    while (mark_len > 0) {
        Block *b = mark_stack[--mark_len];
        char *payload = (char *)b + sizeof(Block);
        if (b->kind == BLOCK_KIND_CORO && b->size >= sizeof(Obj) &&
            ((Obj *)payload)->tag == T_CORO) {
            Coro *c = (Coro *)payload;
#if defined(__wasm__)
            // A suspended flow's stack is still in linear memory; scan from
            // where it switched to the top its start frame recorded.
            if (c->wasm_sp && c->wasm_top)
                scan_stack_range((char *)c->wasm_sp, (char *)c->wasm_top);
#else
            if (c->stack)
                scan_stack_range((char *)c->sp, (char *)c->stack + c->stack_size);
#endif
        }
        // A payload of numbers holds no pointer, so there is nothing here to
        // mark and the walk of it is the whole cost.
        if (b->kind == BLOCK_KIND_NUMBERS || b->kind == BLOCK_KIND_ATOM) continue;
        // Every word is offered, and `mark_word` resolves it only when it lands
        // inside the arena span, where `block_of` can name the block that holds
        // it. That resolution assumes the address is a block's start: an
        // interior pointer -- into the middle of a larger block -- is resolved
        // to nothing, so a structure that carves sub-arrays out of one block is
        // invisible to this walk even though it is alive. ObjMap was built that
        // way once (header plus keys/vals/tags in a single block) and the first
        // collection after a parsed document segfaulted; its arrays are three
        // blocks for that reason. Any new composite must keep every pointer it
        // stores at a block boundary.
        // Four words an iteration: the reject is four instructions, so the
        // loop's own bookkeeping is most of what an all-numbers block costs.
        // Eight is slower (a stack array the compiler does not unroll), and
        // hoisting the size out of the condition is slower again.
#if defined(__wasm__)
        for (size_t off = 0; off + 4 <= b->size; off += 4) {
            uint32_t w;
            memcpy(&w, payload + off, 4);
            mark_word(w);
        }
        continue;
#endif
        size_t off = 0;
        for (; off + 32 <= b->size; off += 32) {
            uintptr_t a, c, d, e;
            memcpy(&a, payload + off, 8);
            memcpy(&c, payload + off + 8, 8);
            memcpy(&d, payload + off + 16, 8);
            memcpy(&e, payload + off + 24, 8);
            mark_word(a);
            mark_word(c);
            mark_word(d);
            mark_word(e);
        }
        for (; off + 16 <= b->size; off += 16) {
            uintptr_t a, c;
            memcpy(&a, payload + off, 8);
            memcpy(&c, payload + off + 8, 8);
            mark_word(a);
            mark_word(c);
        }
        if (off + 8 <= b->size) {
            uintptr_t w;
            memcpy(&w, payload + off, 8);
            mark_word(w);
        }
    }
}

// ---- collection ----------------------------------------------------------

static void sweep(void) {
    gc_live = 0;
    for (Chunk *c = chunks; c; c = c->next) {
        c->live = 0;
        size_t used = chunk_used(c);
        char *p = c->base;
        while ((size_t)(p - c->base) < used) {
            Block *b = (Block *)p;
            if (b->magic != (BLOCK_MAGIC ^ b->size)) {
                // A block freed by an earlier collection: only its magic was
                // cleared (so stale pointers cannot mark it), the header is
                // still intact and it is already on a free list. Skip it and
                // keep sweeping -- stopping here would leave every later
                // block with stale mark bits and could free blocks twice.
                size_t bsize = b->size;
                if (bsize == 0 || (bsize & 7u) ||
                    (size_t)(p + sizeof(Block) + bsize - c->base) > used)
                    break; // genuinely corrupt: stop here
                p += sizeof(Block) + bsize;
                continue;
            }
            if (b->mark) {
                b->mark = 0;
                gc_live += b->size;
                c->live += b->size;
            } else {
                stat_gc_freed_bytes += b->size;
                // Invalidate the magic so stale pointers cannot mark it later.
                b->magic = 0;
                free_push(b);
            }
            p += sizeof(Block) + b->size;
        }
    }
}

static void gc_collect(void) {
    if (!gc_enabled || gc_running) return;
    stat_gc_runs++;
    gc_running = true;
    mark_len = 0;

    // Prefer a linked section over a table installed by a test.
    const char *map_lo = (const char *)tandem_gc_maps_begin;
    const char *map_hi = (const char *)tandem_gc_maps_end;
    if (!stack_sites && map_hi > map_lo) {
        size_t bytes = (size_t)(map_hi - map_lo);
        const TandemGcSite *first = (const TandemGcSite *)map_lo;
        if (bytes >= sizeof(TandemGcSite) && first->call_pc != 0 &&
            first->version == TANDEM_GCMAP_VERSION && first->slot_words >= 1u &&
            first->slot_words <= TANDEM_GCMAP_MAX_WORDS)
            tandem_gc_set_stack_maps(map_lo, bytes);
    }
    // Maps cover the main C stack only; a coroutine stack stays conservative.
    bool precise_stack = false;
#if !defined(__wasm__)
    precise_stack = stack_sites && !(tandem_current_coro && tandem_current_coro->stack);
    // The register file: setjmp spills the callee-saved registers, which are
    // exactly the ones that can hold a live pointer across a call. With precise
    // maps every live reference is in a named frame slot, so a stale register
    // copy must not retain a dead object.
    if (!precise_stack) {
        jmp_buf regs;
        setjmp(regs);
        const char *raw = (const char *)&regs;
        for (size_t i = 0; i + sizeof(uintptr_t) <= sizeof regs; i += sizeof(uintptr_t)) {
            uintptr_t w;
            memcpy(&w, raw + i, sizeof w);
            mark_word(w);
        }
    }
#endif

    // Caches may hold the only reference to an object: drop them.
    tandem_gc_clear_caches();

    // Registered globals (generated code and runtime state).
    for (int i = 0; i < nroot_ranges; i++) {
        uintptr_t *w = (uintptr_t *)root_ranges[i].base;
        for (size_t k = 0; k < root_ranges[i].words; k++) mark_word(w[k]);
    }
    for (int i = 0; i < nroot_fns; i++) root_fns[i].fn();

    // The C stack (or stacks: the scheduler's, plus the running coroutine's,
    // plus every suspended coroutine reached through the heap).
    {
        char here;
        Coro *cur = tandem_current_coro;
#if defined(__wasm__)
        // Every flow has its own stack in linear memory. The running one's
        // top was recorded when the flow started, and the scheduler's top is
        // `stack_high` from tandem_gc_start. The wasm runtime and program are
        // compiled -O0 so every live Value sits in a linear-memory stack slot
        // rather than in a wasm local the scan cannot see.
        if (cur) {
            scan_stack_range(&here, (char *)cur->wasm_top);
            if (tandem_scheduler_sp)
                scan_stack_range((char *)tandem_scheduler_sp, stack_high);
        } else {
            scan_stack_range(&here, stack_high);
        }
#else
        if (precise_stack && !(cur && cur->stack)) {
            scan_stack_with_maps(stack_high);
            if (tandem_scheduler_sp)
                scan_stack_range((char *)tandem_scheduler_sp, stack_high);
        } else if (cur && cur->stack) {
            scan_stack_range(&here, (char *)cur->stack + cur->stack_size);
            if (tandem_scheduler_sp)
                scan_stack_range((char *)tandem_scheduler_sp, stack_high);
        } else {
            scan_stack_range(&here, stack_high);
        }
#endif
    }

    drain_marks();
    sweep();
#if defined(__wasm__)
    wasm_recycle_chunks();
#endif

    gc_allocated = 0;
    gc_threshold = gc_live * 2 > GC_MIN_THRESHOLD ? gc_live * 2 : GC_MIN_THRESHOLD;
    if (gc_stress) gc_threshold = gc_stress_threshold;
    gc_running = false;
}

static void maybe_collect(void) {
    if (gc_allocated >= gc_threshold) gc_collect();
}

// The explicit entry points used by `memory.collect()` and `memory.liveBytes()`.
void tandem_gc_collect(void) { gc_collect(); }
double tandem_gc_live_bytes(void) { return (double)gc_live; }

// Allocation and collection counts, as an object a program can read. The
// numbers are cumulative for the life of the process except `live` and `peak`,
// which describe the heap as of the last collection; `peak` is the high-water
// mark seen by a sweep, not a per-allocation maximum, because sampling every
// allocation would cost more than the number is worth.
// Print the allocation counters when TANDEM_HEAP_STATS is set in the
// environment. The no-std measurement tool uses this to report the number of
// allocations and bytes a collections workload makes; ordinary runs print
// nothing.
void tandem_heap_report(void) {
#if !defined(__wasm__)
    const char *env = getenv("TANDEM_HEAP_STATS");
    if (!env || !*env || strcmp(env, "0") == 0) return;
    if (gc_live > stat_live_peak) stat_live_peak = gc_live;
    fprintf(stderr,
            "Tandem heap: allocs=%zu bytes=%zu live=%zu peak=%zu collections=%zu\n",
            stat_alloc_calls, stat_alloc_bytes, (size_t)gc_live,
            stat_live_peak, stat_gc_runs);
    fflush(stderr);
#endif
}

Value tandem_mem_stats(void) {
    if (gc_live > stat_live_peak) stat_live_peak = gc_live;
    Value o = tandem_objmap_new();
    tandem_objmap_set(o, "allocs", from_double((double)stat_alloc_calls));
    tandem_objmap_set(o, "bytes", from_double((double)stat_alloc_bytes));
    tandem_objmap_set(o, "gcRuns", from_double((double)stat_gc_runs));
    tandem_objmap_set(o, "gcFreed", from_double((double)stat_gc_freed_bytes));
    // Plain object maps are one block each, plus up to four array blocks
    // (keys, vals, tags, slots) allocated as the object grows. Counting them is
    // one increment on a path that already allocates, so a row can say how many
    // blocks an object costs instead of assuming it.
    tandem_objmap_set(o, "objmaps", from_double((double)stat_objmaps));
    tandem_objmap_set(o, "live", from_double((double)gc_live));
    tandem_objmap_set(o, "peak", from_double((double)stat_live_peak));
    tandem_objmap_set(o, "blockLookups", from_double((double)stat_block_lookups));
    tandem_objmap_set(o, "blockLookupScan", from_double((double)stat_block_scan));
    // How many root registrations start-up made: a slot range per static cache
    // and per `--keep`d global, plus one scan function per subsystem. Doubling
    // one of them costs a second mark pass over the same words, which is
    // invisible until something counts.
    tandem_objmap_set(o, "roots", from_double((double)nroot_ranges));
    tandem_objmap_set(o, "rootScans", from_double((double)nroot_fns));
#if defined(__wasm__)
    // What the page is paying for: linear memory as the engine sees it, and
    // how many arena chunks have ever been mapped (spare chunks are reused,
    // so this stops growing once the live set fits).
    tandem_objmap_set(o, "wasmBytes",
                      from_double((double)__builtin_wasm_memory_size(0) * 65536.0));
    tandem_objmap_set(o, "wasmChunks", from_double((double)wasm_chunks_mapped));
    tandem_objmap_set(o, "wasmReleased", from_double((double)wasm_chunks_released));
#endif
    return o;
}

// ---- allocation ----------------------------------------------------------

#if defined(__wasm__)
// Removes every free-list node that points into [base, end). A recycled chunk
// starts empty, so none of its freed blocks may remain reachable from the
// free lists.
static void wasm_scrub_free_lists(char *base, char *end) {
    for (int i = 0; i < GC_EXACT_BINS; i++) {
        FreeBlock **pp = &free_exact[i];
        while (*pp) {
            FreeBlock *fb = *pp;
            char *p = (char *)fb;
            if (p >= base && p < end) *pp = fb->next;
            else pp = &fb->next;
        }
    }
    for (int k = 0; k < GC_SIZE_CLASSES; k++) {
        FreeBlock **pp = &free_lists[k];
        while (*pp) {
            FreeBlock *fb = *pp;
            char *p = (char *)fb;
            if (p >= base && p < end) *pp = fb->next;
            else pp = &fb->next;
        }
        if (!free_lists[k]) free_class_mask &= ~((uint32_t)1 << k);
    }
}

// Called after a sweep on wasm. A chunk other than the active bump chunk that
// has no live payload is detached and remembered as a spare: the next chunk
// request reuses it, so the number of chunks mapped stops at the peak live
// set rounded up to a chunk (the wasm heap itself never shrinks).
static void wasm_recycle_chunks(void) {
    Chunk **pp = &chunks;
    while (*pp) {
        Chunk *c = *pp;
        if (c != chunks && c->live == 0) {
            *pp = c->next;
            wasm_scrub_free_lists(c->base, c->base + c->size);
            c->used = 0;
            c->next = spare_chunks;
            spare_chunks = c;
            spare_count++;
            // Keep a bounded spare list: a program that frees several chunks
            // at once returns the extras to the C allocator instead of
            // holding them for the life of the page.
            while (spare_count > WASM_MAX_SPARES) {
                Chunk **tail = &spare_chunks;
                while ((*tail)->next && (*tail)->next->next) tail = &(*tail)->next;
                Chunk *drop = (*tail)->next ? (*tail)->next : *tail;
                if ((*tail)->next) (*tail)->next = NULL;
                else { *tail = NULL; }
                free(drop->base);
                free(drop->starts);
                free(drop);
                spare_count--;
                wasm_chunks_released++;
            }
        } else {
            pp = &c->next;
        }
    }
}
#endif

static __attribute__((noinline)) bool arena_new_chunk(size_t want) {
    size_t limit = arena_limit_bytes();
    if (arena_total >= limit || want > limit - arena_total) return false;
#if defined(__wasm__)
    // A wasm page pays for any memory it reserves, so the arena grows one
    // small chunk at a time and the collector makes the heap reuse it.
    size_t size = 256u << 10;
#else
    size_t size = TANDEM_ARENA_CHUNK_DEFAULT;
#endif
    while (size < want) size *= 2;
    size_t remaining = limit - arena_total;
    if (size > remaining) size = remaining;
#if defined(__wasm__)
    // Reuse a spare chunk that fits before asking the engine for more memory.
    for (Chunk **pp = &spare_chunks; *pp;) {
        Chunk *c = *pp;
        if (c->size >= size) {
            *pp = c->next;
            spare_count--;
            memset(c->base, 0, c->size);
            memset(c->starts, 0, c->start_words * sizeof(uint64_t));
            c->used = 0;
            c->live = 0;
            c->next = chunks;
            chunks = c;
            arena_ptr = c->base;
            arena_end = c->base + c->size;
            return true;
        }
        pp = &c->next;
    }
#endif
#if defined(__wasm__)
    // wasm32 has one linear memory and no mmap: calloc grows it and hands
    // back zeroed pages, which is what the mmap path below asked for.
    void *mem = calloc(1, size);
    if (!mem) {
        fprintf(stderr, "Tandem: out of memory\n");
        exit(1);
    }
#else
    void *mem = mmap(NULL, size, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (mem == MAP_FAILED) {
        mem = malloc(size);
        if (!mem) {
            fprintf(stderr, "Tandem: out of memory\n");
            exit(1);
        }
    }
#endif
    Chunk *c = (Chunk *)malloc(sizeof(Chunk));
    if (!c) {
        fprintf(stderr, "Tandem: out of memory\n");
        exit(1);
    }
    c->next = chunks;
    c->base = (char *)mem;
    c->size = size;
    if ((uintptr_t)c->base + sizeof(Block) < arena_low)
        arena_low = (uintptr_t)c->base + sizeof(Block);
    if ((uintptr_t)c->base + size > arena_high) arena_high = (uintptr_t)c->base + size;
    arena_span = arena_high - arena_low;
    c->used = 0;
    c->live = 0;
#if defined(__wasm__)
    wasm_chunks_mapped++;
#endif
    c->start_words = (size / 8u + 63u) / 64u;
    c->starts = (uint64_t *)calloc(c->start_words, sizeof(uint64_t));
    if (!c->starts) {
        fprintf(stderr, "Tandem: out of memory\n");
        exit(1);
    }
    chunks = c;
    arena_ptr = c->base;
    arena_end = c->base + size;
    arena_total += size;
    return true;
}

// Reuses a freed block, splitting it when the remainder is worth keeping.
static __attribute__((always_inline)) inline void *free_take(size_t want) {
    if (want <= GC_EXACT_MAX) {
        size_t bin = want / 8;
        assert(bin < GC_EXACT_BINS);
        FreeBlock *fb = free_exact[bin];
        if (fb) {
            free_exact[bin] = fb->next;
            Block *b = (Block *)((char *)fb - sizeof(Block));
            b->mark = 0;
            b->kind = BLOCK_KIND_BYTES;
            b->magic = BLOCK_MAGIC ^ b->size;
            return fb;
        }
    }
    int first = want <= GC_EXACT_MAX ? gc_size_class(GC_EXACT_MAX + 8)
                                     : gc_size_class(want);
    uint32_t mask = free_class_mask & (~(uint32_t)0 << first);
    while (mask) {
        int c = __builtin_ctz(mask);
        mask &= mask - 1;
        FreeBlock **pp = &free_lists[c];
        while (*pp) {
            FreeBlock *fb = *pp;
            Block *b = (Block *)((char *)fb - sizeof(Block));
            if (b->size >= want) {
                *pp = fb->next;
                if (!*pp) free_class_mask &= ~((uint32_t)1 << c);
                size_t extra = b->size - want;
                if (extra >= sizeof(Block) + 8) {
                    Block *rest = (Block *)((char *)fb + want);
                    rest->size = (uint32_t)(extra - sizeof(Block));
                    rest->mark = 0;
                    rest->kind = BLOCK_KIND_BYTES;
                    // Free like a swept block: magic 0 keeps the next
                    // collection from pushing it onto a free list again.
                    rest->magic = 0;
                    free_push(rest);
                    note_block_start(chunk_holding((char *)rest), (char *)rest);
                    b->size = (uint32_t)want;
                }
                b->mark = 0;
                b->kind = BLOCK_KIND_BYTES;
                b->magic = BLOCK_MAGIC ^ b->size;
                return fb;
            }
            pp = &fb->next;
        }
    }
    return NULL;
}

// The slow allocation path: the current chunk cannot hold the request, so
// grow one (or reclaim a freed block when the arena budget refuses to grow)
// and place the block. Kept out of line so the allocation fast path keeps its
// lean prologue.
static __attribute__((noinline)) void *tandem_alloc_slow(size_t size, size_t total) {
    Chunk *cur = chunks;
    size_t used = cur ? (size_t)(arena_ptr - cur->base) : 0;
    if (!arena_new_chunk(total)) {
        if (gc_enabled) {
            gc_collect();
            void *reused = free_take(size);
            if (reused) {
                gc_allocated += size;
                return reused;
            }
        }
        arena_limit_oom();
    }
    if (cur) cur->used = used;
    Block *b = (Block *)arena_ptr;
    note_block_start(chunks, (char *)b);
    b->size = (uint32_t)size;
    b->mark = 0;
    b->magic = BLOCK_MAGIC ^ b->size;
    b->kind = BLOCK_KIND_BYTES;
    void *payload = arena_ptr + sizeof(Block);
    arena_ptr += total;
    gc_allocated += size;
    return payload;
}

void *tandem_alloc(size_t size) {
    size = (size + 7u) & ~(size_t)7u;
    if (size == 0) size = 8;
    stat_alloc_calls++;
    stat_alloc_bytes += size;
    if (gc_enabled) {
        maybe_collect();
        void *reused = free_take(size);
        if (reused) {
            gc_allocated += size;
            return reused;
        }
    }
    size_t total = size + sizeof(Block);
    if ((size_t)(arena_end - arena_ptr) < total)
        return tandem_alloc_slow(size, total);
    Block *b = (Block *)arena_ptr;
    note_block_start(chunks, (char *)b);
    b->size = (uint32_t)size;
    b->mark = 0;
    b->magic = BLOCK_MAGIC ^ b->size;
    b->kind = BLOCK_KIND_BYTES;
    void *payload = arena_ptr + sizeof(Block);
    arena_ptr += total;
    gc_allocated += size;
    return payload;
}

// A coroutine: the collector scans its stack, so its block says what it is.
void *tandem_alloc_coro(size_t size) {
    char *payload = (char *)tandem_alloc(size);
    ((Block *)payload - 1)->kind = BLOCK_KIND_CORO;
    return payload;
}

// Extends the block that holds `payload` in place when it is the newest block
// in the arena, returning its payload (the same address) at the new size, or
// NULL when it cannot be extended: the block is not the tail, or the rest of
// the chunk cannot hold `want` bytes. Only the bump pointer's own tail is
// extended, so the bytes past the old end have never held an object, which is
// what lets the collector keep treating them as absent.
void *tandem_alloc_extend_tail(void *payload, size_t size, size_t want) {
    want = (want + 7u) & ~(size_t)7u;
    if (size == 0 || want <= size || !payload) return NULL;
    Block *b = (Block *)((char *)payload - sizeof(Block));
    if (b->magic != (BLOCK_MAGIC ^ b->size) || b->size != size) return NULL;
    if ((char *)b + sizeof(Block) + b->size != arena_ptr) return NULL;
    if ((size_t)(arena_end - arena_ptr) < want - size) return NULL;
    b->size = (uint32_t)want;
    b->magic = BLOCK_MAGIC ^ b->size;
    arena_ptr = (char *)b + sizeof(Block) + want;
    gc_allocated += want - size;
    stat_alloc_bytes += want - size;
    return payload;
}

// Called once at start-up with the top of the main C stack: from here on
// allocations are collected.

// ---- the block census ----------------------------------------------------
// Where the blocks come from, by creating site. One branch per constructor (not
// per allocation) and nothing else when the census is off, which is why it can
// stay in the tree: `TANDEM_BLOCK_CENSUS=1` reads the environment once at
// start-up and prints the table to stderr at exit. A number that says which
// constructor to attack is worth more than a profile of the allocator, because
// the allocator is the same cost wherever the block came from.
static const char *const census_names[SITE_COUNT] = {
    "str_new", "str_alloc", "string_concat", "array_new", "array_grow",
    "objmap", "objmap_array", "inst", "closure", "cell", "map",
};

#ifdef TANDEM_BLOCK_CENSUS
static bool census_on = true;
#endif
static size_t census_calls[SITE_COUNT];
static size_t census_bytes[SITE_COUNT];

void tandem_census_record(int site, size_t bytes) {
#ifdef TANDEM_BLOCK_CENSUS
    if (!census_on || site < 0 || site >= SITE_COUNT) return;
    census_calls[site]++;
    census_bytes[site] += bytes;
#else
    (void)site;
    (void)bytes;
#endif
}

static int census_cmp(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    if (census_calls[x] < census_calls[y]) return 1;
    if (census_calls[x] > census_calls[y]) return -1;
    return 0;
}

#ifdef TANDEM_BLOCK_CENSUS
static void census_report(void) {
    int order[SITE_COUNT];
    for (int i = 0; i < SITE_COUNT; i++) order[i] = i;
    qsort(order, SITE_COUNT, sizeof order[0], census_cmp);
    fprintf(stderr, "block census: site blocks bytes\n");
    for (int i = 0; i < SITE_COUNT; i++) {
        int s = order[i];
        fprintf(stderr, "block census: %-14s %10zu %12zu\n", census_names[s],
                census_calls[s], census_bytes[s]);
    }
}
#endif

void tandem_gc_start(void *stack_top) {
    stack_high = (char *)stack_top;
    const char *off = getenv("TANDEM_GC_OFF");
    if (off && *off) return; // escape hatch: keep the old never-free behaviour
    gc_enabled = true;
#ifdef TANDEM_BLOCK_CENSUS
    atexit(census_report);
#endif
    const char *stress = getenv("TANDEM_GC_STRESS");
    if (stress && *stress) {
        // A number sets the collection threshold in bytes (default: every
        // allocation, which is only practical for small programs).
        gc_stress = true;
        long v = strtol(stress, NULL, 10);
        gc_stress_threshold = v > 0 ? (size_t)v : 0;
        gc_threshold = gc_stress_threshold;
    }
}

// ---- object helpers -----------------------------------------------------

Value tandem_cell_new(Value v) {
    tandem_census_add(SITE_CELL, sizeof(Cell));
    Cell *c = (Cell *)tandem_alloc(sizeof(Cell));
    c->h.tag = T_CELL;
    c->h.size = sizeof(Cell);
    c->v = v;
    return ptr_value(c);
}

Value tandem_closure_new(void *code, uint32_t nparams, uint32_t flags,
                         uint32_t ncells, uint32_t min_args,
                         uint32_t max_args) {
    size_t size = sizeof(Fn) + (size_t)ncells * sizeof(Value);
    tandem_census_add(SITE_CLOSURE, size);
    Fn *f = (Fn *)tandem_alloc(size);
    f->h.tag = T_FN;
    f->h.size = (uint32_t)size;
    f->nparams = nparams;
    f->flags = flags;
    f->code = code;
    f->ncells = ncells;
    f->min_args = min_args;
    f->max_args = max_args;
    f->pad = 0;
    for (uint32_t i = 0; i < ncells; i++) f->cells[i] = V_UNDEF;
    return ptr_value(f);
}

Value tandem_bound_new(Value recv, uint32_t method) {
    Bound *b = (Bound *)tandem_alloc(sizeof(Bound));
    b->h.tag = T_BOUND;
    b->h.size = sizeof(Bound);
    b->recv = recv;
    b->method = method;
    b->pad = 0;
    return ptr_value(b);
}

Value tandem_make_result(Value value, bool done) {
    Result *r = (Result *)tandem_alloc(sizeof(Result));
    r->h.tag = T_RESULT;
    r->h.size = sizeof(Result);
    r->value = value;
    r->done = done ? 1 : 0;
    r->pad = 0;
    return ptr_value(r);
}

// ---- strings ------------------------------------------------------------

// Whether every byte is below 0x80, eight at a time. Shared with the reader
// that fills a reused buffer.
bool tandem_str_bytes_are_ascii(const char *data, size_t len) {
    size_t i = 0;
    for (; i + 8 <= len; i += 8) {
        uint64_t word;
        memcpy(&word, data + i, sizeof word);
        if (word & 0x8080808080808080ull) return false;
    }
    for (; i < len; i++) {
        if ((unsigned char)data[i] & 0x80) return false;
    }
    return true;
}

static Value char_cache[128];
static bool char_cache_ready = false;

// One-character strings for the Latin-1 supplement, U+0080..U+07FF: 1,920 code
// points, every one of them two bytes wide, and the range that accented Latin,
// Cyrillic, Greek, Hebrew and Arabic live in. They are interned for the same
// reason the ASCII ones are -- a read that answers a character should not
// allocate one, and an interned character is also the same object as the literal
// it compares equal to. Built on the first two-byte read, so an ASCII-only
// program never pays for them.
#define LATIN1_BASE 0x80u
#define LATIN1_COUNT 1920u
static Value latin_cache[LATIN1_COUNT];
static bool latin_cache_ready = false;

static bool str_bytes_are_ascii(const char *data, size_t len) {
    return tandem_str_bytes_are_ascii(data, len);
}

static Str *str_alloc(size_t len, size_t cap) {
    size_t size = tdm_str_bytes(cap);
    Str *s = (Str *)tandem_alloc(size);
    tandem_gc_block_is_atom(s);
    s->h.tag = T_STR;
    s->h.size = (uint32_t)size;
    s->len = (uint32_t)len;
    s->cap = (uint32_t)cap;
    atomic_store_explicit(&s->seek, 0, memory_order_relaxed); // not zeroed: explicit

    s->cplen = STR_CPLEN_UNKNOWN;
    s->pad = 0;
    return s;
}

static size_t format_double_len(double d, char *buf, size_t cap);
static bool is_callable(Value v);

Value tandem_str_new(const char *data, size_t len) {
    tandem_census_add(SITE_STR_NEW, len);
    Str *s = str_alloc(len, len);
    memcpy(s->data, data, len);
    s->data[len] = 0;
    if (str_bytes_are_ascii(data, len)) {
        s->cap |= STR_ASCII;
        s->cplen = (uint32_t)len;
    }
    return ptr_value(s);
}

// For a reader that has the bytes going straight into the string: the block is
// allocated at its final size and the caller writes data[] and then len, the
// terminator and STR_ASCII. Nothing is copied here, which is the whole point.
Str *tandem_str_alloc(size_t len) {
    tandem_census_add(SITE_STR_ALLOC, len);
    return str_alloc(0, len);
}

// Copy one piece of a join into a buffer that has at least eight bytes of slack
// after the text: up to eight bytes move as one load and one store of a
// register, which is what a width switch costs more than. The read is inside
// the piece's own block, whose payload is rounded up to eight bytes, so an
// eight-byte load never leaves it for a piece of eight bytes or fewer.
void tandem_copy_piece(char *dst, const char *src, size_t len) {
    if (len <= 8) {
        uint64_t word;
        memcpy(&word, src, sizeof word);
        memcpy(dst, &word, sizeof word);
        return;
    }
    memcpy(dst, src, len);
}

// Copy one piece of text: a field of a join, or the right-hand side of an
// append. A piece is a few bytes -- "abcd", a field of a line, a single
// character -- and `memcpy` with a length the compiler cannot see is an
// out-of-line call that costs several times the move it performs. Up to two
// words the width is written out, so the compiler emits the load and the store
// itself; longer pieces keep the call, which is where it earns its keep.
void tandem_copy_short(char *dst, const char *src, size_t len) {
    switch (len) {
        case 0: return;
        case 1: dst[0] = src[0]; return;
        case 2: memcpy(dst, src, 2); return;
        case 3: memcpy(dst, src, 3); return;
        case 4: memcpy(dst, src, 4); return;
        case 5: memcpy(dst, src, 5); return;
        case 6: memcpy(dst, src, 6); return;
        case 7: memcpy(dst, src, 7); return;
        case 8: memcpy(dst, src, 8); return;
        case 9: memcpy(dst, src, 8); dst[8] = src[8]; return;
        case 10: memcpy(dst, src, 8); memcpy(dst + 8, src + 8, 2); return;
        case 11: memcpy(dst, src, 8); memcpy(dst + 8, src + 8, 3); return;
        case 12: memcpy(dst, src, 8); memcpy(dst + 8, src + 8, 4); return;
        case 13: memcpy(dst, src, 8); memcpy(dst + 8, src + 8, 5); return;
        case 14: memcpy(dst, src, 8); memcpy(dst + 8, src + 8, 6); return;
        case 15: memcpy(dst, src, 8); memcpy(dst + 8, src + 8, 7); return;
        case 16: memcpy(dst, src, 16); return;
        default: memcpy(dst, src, len); return;
    }
}

void tandem_str_freeze(Value v) {
    if (!is_str(v) || is_sstr(v)) return;
    Str *s = (Str *)to_ptr(v);
    if (s->cap & STR_OWNED) s->cap &= ~STR_OWNED;
}

// A short string as a heap Str: a copy with room in its own block. Used where
// a reader needs a Str* that outlives a statement (a hoisted loop header, a C
// API that stores the pointer). A heap string and any other value come back
// unchanged.
Value tandem_str_materialize(Value v) {
    if (!is_sstr(v)) return v;
    char buf[8];
    uint32_t n = sstr_put_bytes(v, buf);
    Str *s = str_alloc(n, n);
    memcpy(s->data, buf, n);
    s->data[n] = 0;
    if (sstr_is_ascii(v)) {
        s->cap |= STR_ASCII;
        s->cplen = n;
    }
    return ptr_value(s);
}

// `*slot = *slot + add`, for the pattern `s = s + e` and `s += e`.
//
// Building a string in a loop by concatenation copies the whole prefix every
// time, which is quadratic. When the buffer is one this function allocated and
// nothing else refers to, the append happens in place and the cost is
// amortised constant. Anything else falls back to allocating a fresh buffer
// with room to grow, so a later append can take the fast path.
//
// The owned flag is only ever set here, on a buffer this function just
// allocated, and generated code clears it before any other read of the
// variable. That is what makes growing in place safe: no second reference can
// exist while the flag is set.
Value tandem_str_append(Value *slot, Value add) {
    Value cur = *slot;
    Str *x;
    if (is_str(cur)) {
        x = str_view(cur);
    } else {
        cur = tandem_str_from_value(cur);
        x = str_view(cur);
    }
    // The common appends are a string and a number; converting the number
    // straight into a stack buffer avoids allocating a temporary string for it.
    char numbuf[64];
    const char *ydata;
    size_t ylen;
    if (is_str(add)) {
        ydata = str_view(add)->data;
        ylen = str_view(add)->len;
    } else if (is_num(add)) {
        ylen = format_double_len(to_double(add), numbuf, sizeof numbuf);
        ydata = numbuf;
    } else {
        Value sv = tandem_str_from_value(add);
        ydata = str_view(sv)->data;
        ylen = str_view(sv)->len;
    }
    size_t xlen = x->len;
    size_t need = xlen + ylen;

    if ((x->cap & STR_OWNED) && need <= STR_CAP(x->cap)) {
        char *dst = x->data + xlen;
        // The eight-byte store is only allowed to run past the text it copied
        // into the block's own padding. A capacity whose rounded block leaves
        // fewer than eight bytes after `cap` would spill into the next block's
        // header and corrupt its size, so fall back to an exact copy there.
        size_t avail = ((Block *)x - 1)->size - sizeof(Str);
        if (ylen <= 8 && xlen + 8 <= avail) {
            uint64_t word;
            memcpy(&word, ydata, 8);
            memcpy(dst, &word, 8);
        } else {
            tandem_copy_short(dst, ydata, ylen);
        }
        x->len = (uint32_t)need;
        x->data[need] = 0;
        // The bytes changed under the cached count, so it has to be extended or
        // dropped. A trail of appends in a loop is exactly the case that must
        // not re-walk the string, and the ASCII answer is needed twice, so it is
        // taken once. Both the shapes this is called with in practice already
        // know the answer: a number formats to ASCII by construction, and a
        // string carries its own flag, so neither has to be scanned.
        bool add_ascii = true;
        if (is_str(add)) {
            Str *y = str_view(add);
            // An allocated string carries its flag. A literal carries no
            // capacity word to hold one, and its code-point count is not a
            // substitute for it: a byte of 0x80..0xBF that starts no sequence
            // counts as a code point of its own, so a string can have as many
            // code points as bytes while holding a byte that is not ASCII. Its
            // bytes answer, and a literal is short enough to look at.
            add_ascii = (y->cap & STR_ASCII) != 0 ||
                        (y->cap == 0 && str_bytes_are_ascii(y->data, y->len));
        } else if (!is_num(add)) {
            add_ascii = str_bytes_are_ascii(ydata, ylen);
        }
        if (x->cplen != STR_CPLEN_UNKNOWN) {
            if (add_ascii) {
                x->cplen += (uint32_t)ylen;
            } else if (is_str(add) && str_view(add)->cplen != STR_CPLEN_UNKNOWN) {
                x->cplen += str_view(add)->cplen;
            } else {
                x->cplen = STR_CPLEN_UNKNOWN;
            }
        }
        if (!add_ascii) x->cap &= ~STR_ASCII;
        return cur;
    }

    size_t cap = need * 2;
    if (cap < 32) cap = 32;
    Str *s = str_alloc(need, cap);
    s->cap |= STR_OWNED;
    memcpy(s->data, x->data, xlen);
    tandem_copy_short(s->data + xlen, ydata, ylen);
    s->data[need] = 0;
    // The prefix's flags answer for the prefix, so a growth out of a buffer that
    // was ASCII does not walk the bytes again to learn what it already knew.
    // ydata is a stack buffer for a number, so its flag is the scan's answer.
    bool x_ascii = (x->cap & STR_ASCII) != 0;
    bool y_ascii = is_str(add) ? (str_view(add)->cap & STR_ASCII) != 0
                               : str_bytes_are_ascii(ydata, ylen);
    if (x_ascii && y_ascii) {
        s->cap |= STR_ASCII;
        s->cplen = (uint32_t)need;
    } else if (str_bytes_are_ascii(s->data, need)) {
        s->cap |= STR_ASCII;
        s->cplen = (uint32_t)need;
    } else if (x->cplen != STR_CPLEN_UNKNOWN && is_str(add) &&
               str_view(add)->cplen != STR_CPLEN_UNKNOWN) {
        s->cplen = x->cplen + str_view(add)->cplen;
    }
    Value out = ptr_value(s);
    *slot = out;
    return out;
}

// The digits of a non-negative integer, and the count of them.
//
// Every number-to-text path in this file needs both, and it needs the count
// first: a string's block is allocated at its final length, so a writer that
// learns the digit count only after producing the digits has to build them
// backwards in a scratch buffer and copy them out in reverse. Here the count is
// one load and a correction, which lets the digits be written once, forwards,
// where they belong. Two digits leave the value per division and one table
// lookup names them, so a division buys two digits of progress instead of one.
static const char decimal_pairs[200] =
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

static const uint64_t decimal_pow10[20] = {
    1ULL, 10ULL, 100ULL, 1000ULL, 10000ULL, 100000ULL, 1000000ULL, 10000000ULL,
    100000000ULL, 1000000000ULL, 10000000000ULL, 100000000000ULL, 1000000000000ULL,
    10000000000000ULL, 100000000000000ULL, 1000000000000000ULL, 10000000000000000ULL,
    100000000000000000ULL, 1000000000000000000ULL, 10000000000000000000ULL,
};

// How many decimal digits `u` has: at least one, because zero is one digit.
// `(bits * 1233) >> 12` is floor(bits * log10 2) to within a thousandth at the
// widths a uint64 reaches, so it is the digit count for the largest value of that
// width and the correction decides which side of the power of ten `u` sits on.
// The correction reads both neighbours rather than trusting the estimate: an
// underestimate would answer one digit short, and one digit short is a string
// written past the end of its block.
static int u64_digits(uint64_t u) {
    if (u == 0) return 1;
    int bits = 64 - __builtin_clzll(u);
    int d = (bits * 1233) >> 12;
    if (u < decimal_pow10[d]) d--;
    else if (d < 19 && u >= decimal_pow10[d + 1]) d++;
    return d + 1;
}

// Writes `nd` digits of `u` into `dst` (which must have room for them). The last
// pair goes in first so the leftover single digit, when there is one, lands at the
// front where it belongs.
static void u64_write_digits(char *dst, uint64_t u, int nd) {
    char *w = dst + nd;
    while (u >= 100) {
        unsigned r = (unsigned)(u % 100);
        u /= 100;
        w -= 2;
        memcpy(w, decimal_pairs + r * 2, 2);
    }
    if (u >= 10) {
        w -= 2;
        memcpy(w, decimal_pairs + u * 2, 2);
    } else {
        *--w = (char)('0' + u);
    }
}

// Writes the decimal form of an integral double without going through
// snprintf, which costs more than the rest of a small number-to-string
// conversion put together. Only used below 2^53, where the double is exactly
// an integer and the digits below are the ones `%.0f` would print. Returns the
// length written.
static size_t format_small_integer(double d, char *buf) {
    bool negative = d < 0;
    uint64_t u = (uint64_t)(negative ? -d : d);
    size_t at = 0;
    if (negative) buf[at++] = '-';
    int nd = u64_digits(u);
    u64_write_digits(buf + at, u, nd);
    buf[at + (size_t)nd] = 0;
    return at + (size_t)nd;
}

// Returns the length written, so callers that only need the digits do not have
// to scan for the terminator.
static size_t format_double_len(double d, char *buf, size_t cap) {
    if (d != d) {
        snprintf(buf, cap, "NaN");
        return strlen(buf);
    }
    if (d == 0.0) {
        buf[0] = '0';
        buf[1] = 0;
        return 1;
    }
    if (d == (double)INFINITY) {
        snprintf(buf, cap, "Infinity");
        return strlen(buf);
    }
    if (d == -(double)INFINITY) {
        snprintf(buf, cap, "-Infinity");
        return strlen(buf);
    }
    // Past 2^53 the double is not an exact integer, so "%.0f" printed the exact
    // binary value -- 12345678901234567890 came out "12345678901234567168" --
    // where the reference prints the shortest decimal that reads back as the
    // same double, "12345678901234567000". The shortest formatter answers that
    // for every value, so only the exact-integer fast path remains.
    if (d == floor(d) && fabs(d) < 9007199254740992.0 && cap >= 32)
        return format_small_integer(d, buf);
    return tandem_numfmt(d, buf, cap);
}

void tandem_format_double(double d, char *buf, size_t cap) {
    format_double_len(d, buf, cap);
}

// The commonest conversion in the whole runtime is a small integer, and it is
// the one every digit costs twice in: `format_double_len` has to ask `floor`
// whether the double is integral, the digits are then written into a scratch
// buffer and copied into the string, and the copy's bytes are scanned to learn
// that decimal digits are ASCII. Here the integrality is a cast, the digit
// count is known before the block exists, and the digits go straight into it --
// so the conversion keeps one pass over the digits and no copy at all. Outside
// 2^53 the double is not exactly an integer and the formatter decides as before.
Value tandem_str_from_double(double d) {
    if (fabs(d) < 9007199254740992.0) {
        int64_t n = (int64_t)d;
        if ((double)n == d) {
            bool negative = n < 0;
            uint64_t u = negative ? (uint64_t)(-n) : (uint64_t)n;
            int ndigits = u64_digits(u);
            size_t len = (size_t)ndigits + (negative ? 1u : 0u);
            if (len <= SSTR_MAX) {
                char sbuf[8];
                char *w = sbuf;
                if (negative) *w++ = '-';
                u64_write_digits(w, u, ndigits);
                return sstr_value(sbuf, len);
            }
            Str *s = str_alloc(0, len);
            char *w = s->data;
            if (negative) *w++ = '-';
            u64_write_digits(w, u, ndigits);
            s->data[len] = 0;
            s->len = (uint32_t)len;
            s->cap |= STR_ASCII;
            s->cplen = (uint32_t)len;
            return ptr_value(s);
        }
    }
    char buf[64];
    tandem_format_double(d, buf, sizeof buf);
    size_t n = strlen(buf);
    if (n <= SSTR_MAX) return sstr_value(buf, n);
    return tandem_str_new(buf, n);
}

// Both the formatter and the array join below follow a value's contents
// recursively, so both need to know when they come back to a container they
// are already inside. The containers on the current path live here; the walk
// is synchronous and balanced, so the path empties again as it unwinds. It is
// also the depth bound: a route longer than the path stops there instead of
// exhausting the C stack.
//
// The bound follows the measured cost of one level. clang -fstack-usage at
// the runtime's own -O2 gives tandem_format 56 bytes, format_value 152 and
// tandem_format_instance 56, so an instance level costs 264 bytes and an
// array level 208; the join path costs 216 per level in tandem_str_from_value.
// 256 levels are therefore under 68 KB. That is a quarter of a coroutine's
// default 256 KB stack (and a rounding error on the main thread's 8 MB), so a
// format deep enough to reach the bound still leaves a coroutine room to
// unwind. Cutting TANDEM_CORO_STACK below about 100 KB and then formatting a
// structure near the bound in a coroutine is the one way left to exhaust it.
#define FORMAT_PATH_MAX 256

static __thread const Obj *format_path[FORMAT_PATH_MAX];
static __thread uint32_t format_path_len;

static bool format_path_has(const Obj *o) {
    for (uint32_t i = 0; i < format_path_len; i++) {
        if (format_path[i] == o) return true;
    }
    return false;
}

// False when `o` is already on the path, or the path is full: the caller has
// to stop rather than descend.
static bool format_path_push(const Obj *o) {
    if (format_path_len == FORMAT_PATH_MAX || format_path_has(o)) return false;
    format_path[format_path_len++] = o;
    return true;
}

static void format_path_pop(void) { format_path_len--; }

// The inspection form of a value: what it prints as when it has no toString of
// its own to answer with.
static Value str_of_representation(Value v) {
    char *buf = NULL;
    size_t len = 0, cap = 0;
    tandem_format(v, &buf, &len, &cap, false);
    Value s = tandem_str_new(buf ? buf : "", len);
    free(buf);
    return s;
}

// A value's own toString, when it has one: a class method on an instance, or a
// function-valued `toString` property of a plain object. False means there is
// nothing to call, so the caller prints the representation instead.
//
// The value stays on the conversion path while the method runs and while its
// result is converted, so a toString that comes back to the value it belongs
// to reports the cycle rather than looping forever.
static bool str_from_own_tostring(Value v, Value method, Value *out) {
    if (!is_callable(method)) return false;
    if (!format_path_push((Obj *)to_ptr(v))) return false;
    Value argv[1] = {V_UNDEF};
    // A class method is handed the instance as its receiver; a plain object's
    // toString is an ordinary function value, which is called the way any other
    // function value is, so a closure still sees what it captured.
    Value r = is_inst(v) ? tandem_invoke(v, method, 0, argv, 0, 0)
                         : tandem_call(method, 0, argv, 0, 0);
    // A string result stands on its own; anything else is converted again, the
    // way JavaScript coerces a toString result that is not a string.
    *out = is_str(r) ? r : tandem_str_from_value(r);
    format_path_pop();
    return true;
}

// One element's text inside a join. A nullish element contributes an empty
// field, which is deliberately not what `String(null)` makes of it: `[null]`
// joins to "" while `String(null)` is "null", and `"x" + null` is "xnull".
// The rule is the join's, so it stays here rather than in the conversion every
// other string form uses -- and it applies at every depth, because a nested
// array is joined by the same path.
Value tandem_join_item(Value e) {
    if (e == V_NULL || e == V_UNDEF) return tandem_str_new("", 0);
    return tandem_str_from_value(e);
}

Value tandem_str_from_value(Value v) {
    if (is_str(v)) return v;
    if (is_num(v)) return tandem_str_from_double(to_double(v));
    if (is_imm(v)) {
        switch (imm_code(v)) {
            case 0: return tandem_str_new("false", 5);
            case 1: return tandem_str_new("true", 4);
            case 2: return tandem_str_new("null", 4);
            case 3: return tandem_str_new("undefined", 9);
            case 16: return tandem_str_new("Math", 4);
            case 17: return tandem_str_new("JSON", 4);
            case 18: return tandem_str_new("Promise", 7);
            case 19: return tandem_str_new("Date", 4);
            case 24: return tandem_str_new("net", 3);
            case 25: return tandem_str_new("http", 4);
            case 26: return tandem_str_new("ws", 2);
            case 27: return tandem_str_new("h2", 2);
            default: break;
        }
    }
    if (is_ptr(v)) {
        Obj *o = (Obj *)to_ptr(v);
        switch (o->tag) {
            case T_ARR: {
                Arr *a = (Arr *)o;
                if (!format_path_push(o)) {
                    // A join that comes back to an array it is already inside
                    // contributes nothing, the way a cyclic Array#toString does.
                    // One cut off by the depth bound says that it was cut.
                    if (format_path_has(o)) return tandem_str_new("", 0);
                    return tandem_str_new("[...]", 5);
                }
                // One pass into a plain byte buffer: each element is converted
                // once and copied out before the next conversion allocates, so
                // no converted string has to outlive an allocation and a
                // toString with a side effect still runs once per element.
                size_t cap = a->len ? (size_t)a->len * 8 + 1 : 8;
                char *buf = (char *)tandem_alloc(cap);
                size_t at = 0;
                for (uint32_t i = 0; i < a->len; i++) {
                    Value e = a->data[i];
                    Str *part = str_view(is_str(e) ? e : tandem_join_item(e));
                    size_t need = at + (size_t)part->len + 2;
                    if (need > cap) {
                        size_t grown = cap;
                        while (grown < need) grown *= 2;
                        char *bigger = (char *)tandem_alloc(grown);
                        memcpy(bigger, buf, at);
                        buf = bigger;
                        cap = grown;
                    }
                    if (i) buf[at++] = ',';
                    memcpy(buf + at, part->data, part->len);
                    at += part->len;
                }
                buf[at] = 0;
                format_path_pop();
                return tandem_str_new(buf, at);
            }
            case T_WORD: {
                char buf[32];
                int n = snprintf(buf, sizeof buf, "%llu",
                                 (unsigned long long)((WordBox *)o)->bits);
                return tandem_str_new(buf, (size_t)n);
            }
            case T_FN:
            case T_BOUND:
            case T_MBOUND:
            case T_PARTIAL:
                return tandem_str_new("function", 8);
            case T_CORO:
                return tandem_str_new("coroutine", 9);
            case T_PROMISE:
                return tandem_str_new("promise", 7);
            case T_CLASS: {
                char name[128];
                snprintf(name, sizeof name, "[class %s]", tandem_class_name_of(v));
                return tandem_str_new(name, strlen(name));
            }
            case T_INST: {
                Value out;
                if (str_from_own_tostring(v, tandem_inst_tostring_method(v), &out))
                    return out;
                return str_of_representation(v);
            }
            case T_OBJMAP: {
                Value out;
                Value method = tandem_objmap_get(v, "toString", 0, 0);
                if (str_from_own_tostring(v, method, &out)) return out;
                return str_of_representation(v);
            }
            case T_REGEX:
                return str_of_representation(v);
            default:
                return tandem_str_new("[object Object]", 15);
        }
    }
    return tandem_str_new("undefined", 9);
}

// The result's flags, given whether the text half was ASCII and, when it was
// known, its code-point count: a number is ASCII by construction, so the result
// is ASCII exactly when the string half is, and the counts add up when both are
// known.
static void concat_text_number_flags(Str *s, bool xascii, uint32_t xcplen,
                                     size_t xlen, size_t nlen) {
    size_t len = xlen + nlen;
    if (xascii) {
        s->cap |= STR_ASCII;
        s->cplen = (uint32_t)len;
    } else if (xcplen != STR_CPLEN_UNKNOWN) {
        s->cplen = xcplen + (uint32_t)nlen;
    }
}

// The text half of a concatenation, copied into the front of the result. A piece
// of up to eight bytes is one load and one store: the source's payload is rounded
// up to eight bytes, and the result's block is rounded the same way and is never
// smaller than eight, so neither the read nor the write leaves its block. A piece
// longer than that keeps the `memcpy`, which is where the call earns its keep.
// Writing over the bytes behind the text is what the append path already does --
// they are rewritten by whatever follows and are never read past the terminator.
static void copy_text_first(char *dst, const char *data, size_t n) {
    if (n <= 8) {
        uint64_t word;
        memcpy(&word, data, sizeof word);
        memcpy(dst, &word, sizeof word);
        return;
    }
    memcpy(dst, data, n);
}

// A string and a number is how a key is built: `"k" + n` writes the number into
// the result instead of formatting it into a string of its own and copying that.
// One allocation and one copy of the digits go away, and the text is the same
// because the formatter is the one the conversion falls back to.
//
// The text arrives as bytes rather than a Str so an inline short string never
// has to be presented through a scratch header: its bytes are copied out once
// into a small stack buffer, and its ASCII flag is the one the value carries.
//
// The commoner case is an integral value below 2^53, and there the digits are
// written straight into the destination behind the text half -- no scratch
// buffer, no second copy, and the sign goes in before the first digit. The
// general formatter stays underneath for everything it is needed for: a
// fractional value, NaN, an infinity, and 2^53 and above, where the double is
// not exactly an integer and its digits are their own question.
static Value concat_text_number_parts(const char *xdata, uint32_t xlen, bool xascii,
                                      uint32_t xcplen, double d, bool number_first) {
    if (fabs(d) < 9007199254740992.0) {
        int64_t n = (int64_t)d;
        if ((double)n == d) {
            bool negative = n < 0;
            uint64_t u = negative ? (uint64_t)(-n) : (uint64_t)n;
            int ndigits = u64_digits(u);
            size_t nlen = (size_t)ndigits + (negative ? 1u : 0u);
            size_t len = (size_t)xlen + nlen;
            if (len <= SSTR_MAX) {
                char sbuf[8];
                char *w = sbuf;
                if (number_first) {
                    if (negative) *w++ = '-';
                    u64_write_digits(w, u, ndigits);
                    memcpy(w + ndigits, xdata, xlen);
                } else {
                    memcpy(w, xdata, xlen);
                    w += xlen;
                    if (negative) *w++ = '-';
                    u64_write_digits(w, u, ndigits);
                }
                tandem_census_add(SITE_STRING_CONCAT, len);
                return sstr_value(sbuf, len);
            }
            Str *s = str_alloc(len, len);
            char *w = s->data;
            if (number_first) {
                if (negative) *w++ = '-';
                u64_write_digits(w, u, ndigits);
                // The digits are in front of the text here, so the wide copy has
                // no eight bytes of its own to write over and the piece goes in
                // by length.
                memcpy(w + ndigits, xdata, xlen);
            } else {
                copy_text_first(w, xdata, xlen);
                w += xlen;
                if (negative) *w++ = '-';
                u64_write_digits(w, u, ndigits);
            }
            s->data[len] = 0;
            concat_text_number_flags(s, xascii, xcplen, xlen, nlen);
            tandem_census_add(SITE_STRING_CONCAT, len);
            return ptr_value(s);
        }
    }
    char num[64];
    size_t nlen = format_double_len(d, num, sizeof num);
    size_t len = (size_t)xlen + nlen;
    if (len <= SSTR_MAX) {
        char sbuf[8];
        if (number_first) {
            memcpy(sbuf, num, nlen);
            memcpy(sbuf + nlen, xdata, xlen);
        } else {
            memcpy(sbuf, xdata, xlen);
            memcpy(sbuf + xlen, num, nlen);
        }
        tandem_census_add(SITE_STRING_CONCAT, len);
        return sstr_value(sbuf, len);
    }
    Str *s = str_alloc(len, len);
    if (number_first) {
        memcpy(s->data, num, nlen);
        memcpy(s->data + nlen, xdata, xlen);
    } else {
        memcpy(s->data, xdata, xlen);
        memcpy(s->data + xlen, num, nlen);
    }
    s->data[len] = 0;
    concat_text_number_flags(s, xascii, xcplen, xlen, nlen);
    tandem_census_add(SITE_STRING_CONCAT, len);
    return ptr_value(s);
}

static Value concat_text_number(Str *x, double d, bool number_first) {
    bool xascii = (x->cap & STR_ASCII) != 0 ||
                  (x->cap == 0 && str_bytes_are_ascii(x->data, x->len));
    return concat_text_number_parts(x->data, x->len, xascii, x->cplen, d, number_first);
}

// A string and a number with both static types known: `"k" + n` is how a key is
// built, and the compiler can name the case instead of asking the general
// concatenation to work out which one it has. The tests stay -- a static type is
// not a guarantee, because a subscript past the end of a string is statically a
// string and answers `undefined` -- but the dispatch between the two orders and
// the general path happens once rather than twice.
Value tandem_str_concat_text_num(Value text, Value num) {
    if (is_sstr(text) && is_num(num)) {
        char xbuf[8];
        uint32_t xlen = sstr_put_bytes(text, xbuf);
        bool xascii = sstr_is_ascii(text);
        uint32_t xcplen = xascii ? xlen : STR_CPLEN_UNKNOWN;
        return concat_text_number_parts(xbuf, xlen, xascii, xcplen, to_double(num), false);
    }
    if (is_str(text) && is_num(num))
        return concat_text_number(str_view(text), to_double(num), false);
    return tandem_str_concat(text, num);
}

Value tandem_str_concat_num_text(Value num, Value text) {
    if (is_sstr(text) && is_num(num)) {
        char xbuf[8];
        uint32_t xlen = sstr_put_bytes(text, xbuf);
        bool xascii = sstr_is_ascii(text);
        uint32_t xcplen = xascii ? xlen : STR_CPLEN_UNKNOWN;
        return concat_text_number_parts(xbuf, xlen, xascii, xcplen, to_double(num), true);
    }
    if (is_num(num) && is_str(text))
        return concat_text_number(str_view(text), to_double(num), true);
    return tandem_str_concat(num, text);
}

Value tandem_str_concat(Value a, Value b) {
    if (is_str(a) && is_num(b)) return concat_text_number(str_view(a), to_double(b), false);
    if (is_num(a) && is_str(b)) return concat_text_number(str_view(b), to_double(a), true);
    Value sa = tandem_str_from_value(a);
    Value sb = tandem_str_from_value(b);
    Str *x = str_view(sa);
    Str *y = str_view(sb);
    size_t len = (size_t)x->len + (size_t)y->len;
    if (len <= SSTR_MAX) {
        char sbuf[8];
        memcpy(sbuf, x->data, x->len);
        memcpy(sbuf + x->len, y->data, y->len);
        tandem_census_add(SITE_STRING_CONCAT, len);
        return sstr_value(sbuf, len);
    }
    Str *s = str_alloc(len, len);
    memcpy(s->data, x->data, x->len);
    memcpy(s->data + x->len, y->data, y->len);
    s->data[len] = 0;
    // Both halves are already known: the concatenation is ASCII exactly when
    // they both are, so neither is scanned again. The same goes for the
    // code-point count, which is the sum when both halves have one.
    if ((x->cap & STR_ASCII) && (y->cap & STR_ASCII)) s->cap |= STR_ASCII;
    if (x->cplen != STR_CPLEN_UNKNOWN && y->cplen != STR_CPLEN_UNKNOWN)
        s->cplen = x->cplen + y->cplen;
    tandem_census_add(SITE_STRING_CONCAT, len); return ptr_value(s);
}

bool tandem_str_eq(Value a, Value b) {
    // A subscript past the end of a string answers `undefined`, and its static
    // type is still `string`, so an operand here need not be a string at all.
    // Reference semantics compare two missing characters equal and a missing
    // character with a present one not equal; reading a Str out of a value that
    // is not one is how this used to fault instead of answering.
    bool a_str = is_str(a), b_str = is_str(b);
    if (!a_str || !b_str) return !a_str && !b_str && a == b;
    Str *x = str_view(a);
    Str *y = str_view(b);
    if (x == y) return true;
    if (x->len != y->len) return false;
    return memcmp(x->data, y->data, x->len) == 0;
}

int tandem_str_cmp(Value a, Value b) {
    Str *x = str_view(a);
    Str *y = str_view(b);
    uint32_t n = x->len < y->len ? x->len : y->len;
    int c = memcmp(x->data, y->data, n);
    if (c != 0) return c < 0 ? -1 : 1;
    if (x->len == y->len) return 0;
    return x->len < y->len ? -1 : 1;
}

// The first occurrence of `needle` in `hay`, or NULL. memchr finds candidate
// positions at the platform's vectorised speed and memcmp confirms each one;
// comparing at every position instead costs two orders of magnitude on a text
// scan, which is the difference between 260 MB/s and a gigabyte a second.
const char *tandem_find_bytes(const char *hay, size_t hlen, const char *needle,
                              size_t nlen) {
    if (nlen == 0) return hay;
    if (nlen > hlen) return NULL;
    const char *end = hay + (hlen - nlen);
    const char *p = hay;
    for (;;) {
        const char *q = (const char *)memchr(p, (unsigned char)needle[0],
                                            (size_t)(end - p) + 1);
        if (!q) return NULL;
        if (memcmp(q, needle, nlen) == 0) return q;
        p = q + 1;
    }
}

// ---- UTF-8 ---------------------------------------------------------------
// Strings are UTF-8 bytes. Length, indexing and the position-taking methods
// count code points; an invalid byte counts as one code point of its own, so
// every byte string has a well-defined length. Byte length stays available
// through byteLength(), and the matching methods (includes, startsWith,
// replace, ...) compare whole byte sequences, which is UTF-8-safe.

// The length in bytes of the UTF-8 sequence starting at i (1 for a bad byte).
static size_t utf8_len_at(const char *s, size_t len, size_t i) {
    unsigned char c = (unsigned char)s[i];
    size_t n = 1;
    if (c >= 0xC2 && c <= 0xDF) n = 2;
    else if (c >= 0xE0 && c <= 0xEF) n = 3;
    else if (c >= 0xF0 && c <= 0xF4) n = 4;
    if (i + n > len) return 1;
    for (size_t k = 1; k < n; k++) {
        if (((unsigned char)s[i + k] & 0xC0) != 0x80) return 1;
    }
    return n;
}

// Decodes the code point at byte i; *n gets the sequence's byte length.
static uint32_t utf8_decode_at(const char *s, size_t len, size_t i, size_t *n) {
    size_t l = utf8_len_at(s, len, i);
    *n = l;
    unsigned char c = (unsigned char)s[i];
    if (l == 1) return c;
    uint32_t cp = c & (l == 2 ? 0x1Fu : l == 3 ? 0x0Fu : 0x07u);
    for (size_t k = 1; k < l; k++)
        cp = (cp << 6) | ((unsigned char)s[i + k] & 0x3Fu);
    return cp;
}

// Encodes cp into out (at least 4 bytes); returns the byte length.
size_t tandem_utf8_encode(uint32_t cp, char *out) {
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

// The byte offset one code point before `i`, for a walk that comes from the end
// of the string.
//
// The forward walk advances by utf8_len_at, which treats a malformed sequence as
// single bytes, so this has to be its exact inverse rather than a guess from the
// lead byte: skipping continuation bytes reads a valid sequence backwards and a
// malformed one forwards-and-backwards differently, and the two answers diverge
// on the first byte of a gzipped body or any other non-text string. So the skip
// only proposes a start -- the last byte before `i` that is not a continuation
// byte, within the four a sequence can span -- and utf8_len_at has to agree that
// the sequence declared there ends exactly at `i`. Anything else is not a
// boundary, and stepping one byte back is what a forward walk over the same bytes
// does. One decode per step instead of one per candidate start is 41% of this
// read's walk: the four-start form paid three full decodes to look back a byte.
static size_t utf8_step_back(const char *s, size_t len, size_t i) {
    size_t first = i > 4 ? i - 4 : 0;
    size_t k = i - 1;
    while (k > first && ((unsigned char)s[k] & 0xC0) == 0x80) k--;
    if (k + utf8_len_at(s, len, k) == i) return k;
    return i - 1; // i is not a code point boundary; step one byte, as a walk would
}

// The byte offset of code point `index`, or len when it is past the end.
//
// An ASCII string needs no search: its byte offset is its code-point index.
// Otherwise the walk resumes from the nearest position already known -- this
// string's last lookup, which the walk can follow forwards or backwards, or
// the end of the string when the count of code points is recorded and that is
// nearer. Either direction then costs one step per character passed, which is
// what keeps `for (i = 0; i < n; i++) s[i]` and `for (i = n; i--; ) s[i]`
// linear in the length of the string rather than quadratic.
static size_t cp_to_byte(Str *s, double index) {
    if (index <= 0) return 0;
    size_t want = (size_t)index;
    if (s->cap & STR_ASCII) return want < s->len ? want : s->len;

    // The nearest known code-point position at or before the one asked for,
    // and the nearest one at or after it. A walk starts at whichever of the
    // two is fewer steps away.
    size_t fwd_cp = 0, fwd_byte = 0;
    size_t back_cp = 0, back_byte = 0;
    bool have_back = false;
    uint64_t cached = atomic_load_explicit(&s->seek, memory_order_relaxed);
    if (s->cap && cached) {
        size_t cached_cp = (size_t)(cached >> 32), cached_byte = (size_t)(cached & 0xFFFFFFFFu);
        if (cached_byte <= s->len) {
            if (cached_cp <= want) {
                fwd_cp = cached_cp;
                fwd_byte = cached_byte;
            } else {
                back_cp = cached_cp;
                back_byte = cached_byte;
                have_back = true;
            }
        }
    }
    if (s->cplen != STR_CPLEN_UNKNOWN) {
        size_t total = s->cplen;
        if (want >= total) {
            if (s->cap)
                atomic_store_explicit(&s->seek,
                                      ((uint64_t)total << 32) | (uint64_t)s->len,
                                      memory_order_relaxed);
            return s->len;
        }
        if (!have_back || total - want < back_cp - want) {
            back_cp = total;
            back_byte = s->len;
            have_back = true;
        }
    }
    if (have_back && back_cp - want < want - fwd_cp) {
        while (back_cp > want) {
            back_byte = utf8_step_back(s->data, s->len, back_byte);
            back_cp--;
        }
        if (s->cap)
            atomic_store_explicit(&s->seek,
                                  ((uint64_t)back_cp << 32) | (uint64_t)back_byte,
                                  memory_order_relaxed);
        return back_byte;
    }
    size_t n = fwd_cp, i = fwd_byte;
    while (i < s->len && n < want) {
        i += utf8_len_at(s->data, s->len, i);
        n++;
    }
    // A literal is emitted by the compiler with a zero capacity and lives in
    // read-only memory, so it never takes a cache entry; every allocated
    // string has a non-zero capacity.
    if (s->cap)
        atomic_store_explicit(&s->seek, ((uint64_t)n << 32) | (uint64_t)i,
                              memory_order_relaxed);
    return i;
}

double tandem_str_cp_length(Value v) { return tandem_str_cp_len(str_view(v)); }

static void fail_here(const char *message, int line, int col);

// The same count for a `.length` the compiler emitted on a string-typed
// expression. Such an expression can be a subscript past the end, whose answer
// is `undefined` and whose static type is still `string`, and reading a Str out
// of that is a bad pointer. Reference semantics raise here, so this raises --
// with the message the other property reads use.
double tandem_str_cp_length_at(Value v, int line, int col) {
    if (!is_str(v)) {
        char buf[96];
        snprintf(buf, sizeof buf, "Cannot read 'length' of %s",
                 v == V_NULL ? "null" : "undefined");
        fail_here(buf, line, col);
    }
    return tandem_str_cp_len(str_view(v));
}

// The code point at a code-point index, or NAN when out of range.
//
// A walk that asks for the index after the one the header remembers -- which is
// every pass of `for (let i = 0; i < s.length; i++) s.charCodeAt(i)` -- decodes
// one sequence and steps the header to the next one. The general path below
// would decode that sequence twice: once inside cp_to_byte, to find where the
// character starts, and again here, to read it. On a non-ASCII string that
// double decode is most of what a per-character loop costs.
double tandem_str_cp_at(Value v, double index) {
    Str *s = str_view(v);
    if (index < 0) return NAN;
    // The sequential arm is refused unless the index really is the next integer
    // after the remembered one: a fraction, a NaN, a double too large to be an
    // index and a lookup that went backwards all take the walk, and the answer
    // is the walk's. The byte bound is the cheap form of "inside this string":
    // a code-point index is never at or past the byte length.
    if (!(s->cap & STR_ASCII) && index >= 1 && index < (double)s->len &&
        index == (double)(size_t)index) {
        uint64_t cached = atomic_load_explicit(&s->seek, memory_order_relaxed);
        if (cached) {
            size_t cached_cp = (size_t)(cached >> 32);
            size_t cached_byte = (size_t)(cached & 0xFFFFFFFFu);
            if (cached_cp + 1 == (size_t)index && cached_byte < s->len) {
                // The header holds where the previous code point starts, so the
                // one asked for starts after its bytes end.
                size_t off = cached_byte + utf8_len_at(s->data, s->len, cached_byte);
                if (off < s->len) {
                    size_t n;
                    uint32_t cp = utf8_decode_at(s->data, s->len, off, &n);
                    atomic_store_explicit(&s->seek,
                                          ((uint64_t)cached_cp + 1) << 32 | (uint64_t)off,
                                          memory_order_relaxed);
                    return (double)cp;
                }
            }
        }
    }
    size_t i = cp_to_byte(s, index);
    if (i >= s->len) return NAN;
    size_t n;
    return (double)utf8_decode_at(s->data, s->len, i, &n);
}

// The number of code points before byte offset `at`.
static double byte_to_cp(const Str *s, size_t at) {
    double n = 0;
    for (size_t i = 0; i < at && i < s->len; n++)
        i += utf8_len_at(s->data, s->len, i);
    return n;
}

static Value str_new_cp(uint32_t cp) {
    char buf[4];
    size_t n = tandem_utf8_encode(cp, buf);
    return tandem_str_new(buf, n);
}

static Value ascii_char(unsigned char ch) {
    if (!char_cache_ready) {
        for (int k = 0; k < 128; k++) {
            char buf[2] = {(char)k, 0};
            char_cache[k] = tandem_str_new(buf, 1);
        }
        char_cache_ready = true;
    }
    return char_cache[ch];
}

// The read of a character that is not a single ASCII byte: the byte offset for
// the index, the UTF-8 length, and a string built for a code point too wide for
// the interned table. It is out of line so that growing it cannot change how the
// common read beside it is compiled -- inlined into that read it cost the
// non-ASCII read three per cent while the ASCII one got faster.
static Value latin1_char(unsigned cp) {
    if (!latin_cache_ready) {
        for (unsigned k = 0; k < LATIN1_COUNT; k++) {
            unsigned c = LATIN1_BASE + k;
            char buf[2] = {(char)(0xC0 | (c >> 6)), (char)(0x80 | (c & 0x3F))};
            latin_cache[k] = tandem_str_new(buf, 2);
        }
        latin_cache_ready = true;
    }
    return latin_cache[cp - LATIN1_BASE];
}

static __attribute__((noinline)) Value str_char_wide(Str *str, double index) {
    size_t i = cp_to_byte(str, index);
    if (i >= str->len) return V_UNDEF;
    size_t n = utf8_len_at(str->data, str->len, i);
    unsigned char ch = (unsigned char)str->data[i];
    if (n == 1 && ch < 128) return ascii_char(ch);
    // A two-byte character in the Latin-1 supplement is one of 1,920 strings the
    // program already has: answering it from the table is a load instead of an
    // allocation, and it is the same object the identical literal is, so the two
    // compare equal by pointer the way ASCII characters do. Wider characters --
    // three and four bytes -- are still built for the read that asks for them.
    if (n == 2) {
        unsigned cp = ((unsigned)(ch & 0x1Fu) << 6) |
                      ((unsigned char)str->data[i + 1] & 0x3Fu);
        if (cp >= LATIN1_BASE && cp < LATIN1_BASE + LATIN1_COUNT)
            return latin1_char(cp);
    }
    return tandem_str_new(str->data + i, n);
}

Value tandem_str_char(Value s, double index) {
    Str *str = str_view(s);
    // An index that is not a whole number inside the string is not a character
    // of it: reference semantics answer `undefined`, and NaN fails the same test
    // without needing a case of its own.
    if (!(index >= 0) || index != floor(index)) return V_UNDEF;
    // A string with as many code points as bytes has one byte per code point,
    // so the index is the offset and the byte is the character, which below 128
    // is already interned. That is the read a loop storing a character in a
    // variable makes once per character; the wide path asks for the byte
    // offset, the UTF-8 length and the code point on top.
    //
    // The flag answers it for every allocated ASCII string. A literal, with no
    // capacity word to hold the flag, answers it with its code-point count --
    // but a count equal to the byte length does not make a string ASCII: an
    // invalid byte counts as one code point of its own, so a string can have
    // three bytes and three code points while one of those bytes is not a
    // character of the interned table. The byte decides, and it is already
    // loaded, so the wide path answers the ones that are not ASCII.
    if (str->cap & STR_ASCII) {
        if (index >= (double)str->len) return V_UNDEF;
        return ascii_char((unsigned char)str->data[(size_t)index]);
    }
    if (str->cplen == str->len) {
        if (index >= (double)str->len) return V_UNDEF;
        unsigned char b = (unsigned char)str->data[(size_t)index];
        if (b < 128) return ascii_char(b);
    }
    return str_char_wide(str, index);
}

// Whether the code point at `i` in `a` equals the code point at `j` in `b`,
// which is what `a[i] === b[j]` asks. Comparing the code points directly
// allocates nothing and skips building two one-character strings, and that is
// the inner loop of every string-matching algorithm written with subscripts.
// An index out of range behaves as the undefined `s[i]` returns would: two
// missing characters are equal, one missing character is not.
int tandem_str_char_eq(Value av, double i, Value bv, double j) {
    Str *a = str_view(av);
    Str *b = str_view(bv);
    size_t ai = 0, an = 0, bi = 0, bn = 0;
    bool a_ok = i >= 0 && i == floor(i);
    bool b_ok = j >= 0 && j == floor(j);
    if (a_ok) {
        ai = cp_to_byte(a, i);
        a_ok = ai < a->len;
        if (a_ok) an = utf8_len_at(a->data, a->len, ai);
    }
    if (b_ok) {
        bi = cp_to_byte(b, j);
        b_ok = bi < b->len;
        if (b_ok) bn = utf8_len_at(b->data, b->len, bi);
    }
    if (!a_ok || !b_ok) return a_ok == b_ok;
    return an == bn && memcmp(a->data + ai, b->data + bi, an) == 0;
}

// The string methods count code points the same way the subscript does, so
// they share its two lookups rather than walking the string twice over.
size_t tandem_str_byte_index(Str *s, double index) { return cp_to_byte(s, index); }

// The number of code points, which is what `length` returns. Counting walks the
// whole string, and a loop that reads `.length` on every iteration would walk it
// every time, so the answer is kept in the object once it is known. A literal
// carries the count its bytes were compiled with and has no capacity word
// (cap == 0), so it is never written to.
double tandem_str_cp_len(Str *s) {
    if (s->cplen != STR_CPLEN_UNKNOWN) return (double)s->cplen;
    if (s->cap & STR_ASCII) return (double)s->len;
    double n = 0;
    for (size_t i = 0; i < s->len;) {
        i += utf8_len_at(s->data, s->len, i);
        n++;
    }
    if (s->cap) s->cplen = (uint32_t)n;
    return n;
}

double tandem_str_cp_index(Str *s, size_t at) {
    if (at >= s->len) at = s->len;
    if (s->cap & STR_ASCII) return (double)at;
    return byte_to_cp(s, at);
}

// Decodes one code point at *i and advances *i past it.
uint32_t tandem_utf8_next(const char *s, size_t len, size_t *i) {
    size_t n;
    uint32_t cp = utf8_decode_at(s, len, *i, &n);
    *i += n;
    return cp;
}

// ---- extended grapheme clusters (UAX #29) --------------------------------
//
// The GB1..GB13 rules over the Grapheme_Cluster_Break property. The large
// property tables (Extend, SpacingMark, Control) are generated from the
// Unicode database; the small fixed sets are written here.

enum {
    GB_OTHER,
    GB_CR,
    GB_LF,
    GB_CONTROL,
    GB_EXTEND,
    GB_ZWJ,
    GB_RI,
    GB_PREPEND,
    GB_SPACING,
    GB_L,
    GB_V,
    GB_T,
    GB_LV,
    GB_LVT,
    GB_EXTPICT,
};

#define RANGE_COUNT(t) (sizeof(t) / sizeof(t[0]))

static bool range_has(const uint32_t (*table)[2], size_t n, uint32_t cp) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (cp < table[mid][0]) hi = mid;
        else if (cp > table[mid][1]) lo = mid + 1;
        else return true;
    }
    return false;
}

static const uint32_t prepend_ranges[][2] = {
    {0x600, 0x605}, {0x6DD, 0x6DD}, {0x70F, 0x70F}, {0x890, 0x891},
    {0x8E2, 0x8E2}, {0xD4E, 0xD4E}, {0x110BD, 0x110BD}, {0x110CD, 0x110CD},
    {0x111C2, 0x111C3}, {0x1193F, 0x1193F}, {0x11941, 0x11941},
    {0x11A3A, 0x11A3A}, {0x11A84, 0x11A89}, {0x11D46, 0x11D46},
    {0x11F02, 0x11F02},
};

// Extended_Pictographic, the property GB11 needs: the emoji blocks plus the
// pictographic symbols elsewhere. Broad at the block edges, exact for emoji.
static const uint32_t extpict_bmp[][2] = {
    {0xA9, 0xA9}, {0xAE, 0xAE}, {0x203C, 0x203C}, {0x2049, 0x2049},
    {0x2122, 0x2122}, {0x2139, 0x2139}, {0x2194, 0x2199}, {0x21A9, 0x21AA},
    {0x231A, 0x231B}, {0x2328, 0x2328}, {0x2388, 0x2388}, {0x23CF, 0x23CF},
    {0x23E9, 0x23F3}, {0x23F8, 0x23FA}, {0x24C2, 0x24C2}, {0x25AA, 0x25AB},
    {0x25B6, 0x25B6}, {0x25C0, 0x25C0}, {0x25FB, 0x25FE}, {0x2600, 0x2605},
    {0x2607, 0x2612}, {0x2614, 0x2685}, {0x2690, 0x2705}, {0x2708, 0x2712},
    {0x2714, 0x2714}, {0x2716, 0x2716}, {0x271D, 0x271D}, {0x2721, 0x2721},
    {0x2728, 0x2728}, {0x2733, 0x2734}, {0x2744, 0x2744}, {0x2747, 0x2747},
    {0x274C, 0x274C}, {0x274E, 0x274E}, {0x2753, 0x2755}, {0x2757, 0x2757},
    {0x2763, 0x2767}, {0x2795, 0x2797}, {0x27A1, 0x27A1}, {0x27B0, 0x27B0},
    {0x27BF, 0x27BF}, {0x2934, 0x2935}, {0x2B05, 0x2B07}, {0x2B1B, 0x2B1C},
    {0x2B50, 0x2B50}, {0x2B55, 0x2B55}, {0x3030, 0x3030}, {0x303D, 0x303D},
    {0x3297, 0x3297}, {0x3299, 0x3299},
};

static bool is_extended_pictographic(uint32_t cp) {
    if (cp >= 0x1F000 && cp <= 0x1FAFF) return true;
    if (cp >= 0x1FC00 && cp <= 0x1FFFD) return true;
    return range_has(extpict_bmp, RANGE_COUNT(extpict_bmp), cp);
}

static int grapheme_prop(uint32_t cp) {
    if (cp == 0x0D) return GB_CR;
    if (cp == 0x0A) return GB_LF;
    if (cp == 0x200D) return GB_ZWJ;
    if (cp >= 0x1F1E6 && cp <= 0x1F1FF) return GB_RI;
    if ((cp >= 0x1100 && cp <= 0x115F) || (cp >= 0xA960 && cp <= 0xA97C))
        return GB_L;
    if ((cp >= 0x1160 && cp <= 0x11A7) || (cp >= 0xD7B0 && cp <= 0xD7C6))
        return GB_V;
    if ((cp >= 0x11A8 && cp <= 0x11FF) || (cp >= 0xD7CB && cp <= 0xD7FB))
        return GB_T;
    if (cp >= 0xAC00 && cp <= 0xD7A3)
        return (cp - 0xAC00) % 28 == 0 ? GB_LV : GB_LVT;
    if (range_has(prepend_ranges, RANGE_COUNT(prepend_ranges), cp)) return GB_PREPEND;
    if (range_has(unicode_extend_ranges, RANGE_COUNT(unicode_extend_ranges), cp))
        return GB_EXTEND;
    if (range_has(unicode_control_ranges, RANGE_COUNT(unicode_control_ranges), cp))
        return GB_CONTROL;
    if (range_has(unicode_spacing_ranges, RANGE_COUNT(unicode_spacing_ranges), cp))
        return GB_SPACING;
    if (is_extended_pictographic(cp)) return GB_EXTPICT;
    return GB_OTHER;
}

// The byte length of the extended grapheme cluster starting at `at`.
size_t tandem_grapheme_next(const char *s, size_t len, size_t at) {
    if (at >= len) return 0;
    size_t i = at, n;
    int prev = grapheme_prop(utf8_decode_at(s, len, i, &n));
    i += n;
    int ri = prev == GB_RI ? 1 : 0;
    int pict = prev == GB_EXTPICT ? 1 : 0;
    while (i < len) {
        size_t start = i;
        int next = grapheme_prop(utf8_decode_at(s, len, i, &n));
        bool join;
        if (prev == GB_CR && next == GB_LF) join = true;                          // GB3
        else if (prev == GB_CONTROL || prev == GB_CR || prev == GB_LF) join = false; // GB4
        else if (next == GB_CONTROL || next == GB_CR || next == GB_LF) join = false; // GB5
        else if (prev == GB_L &&
                 (next == GB_L || next == GB_V || next == GB_LV || next == GB_LVT))
            join = true;                                                         // GB6
        else if ((prev == GB_LV || prev == GB_V) && (next == GB_V || next == GB_T))
            join = true;                                                         // GB7
        else if ((prev == GB_LVT || prev == GB_T) && next == GB_T) join = true;   // GB8
        else if (next == GB_EXTEND || next == GB_ZWJ) join = true;                // GB9
        else if (next == GB_SPACING) join = true;                                 // GB9a
        else if (prev == GB_PREPEND) join = true;                                 // GB9b
        else if (pict == 3 && next == GB_EXTPICT) join = true;                    // GB11
        else if (prev == GB_RI && next == GB_RI && (ri & 1)) join = true;         // GB12/13
        else join = false;                                                       // GB999
        if (!join) break;
        // State for the rules that look further back.
        if (next == GB_RI) ri++;
        else if (next != GB_EXTEND && next != GB_ZWJ) ri = 0;
        if (next == GB_EXTPICT) pict = 1;
        else if (pict == 1 && next == GB_EXTEND) pict = 2;
        else if (pict == 2 && next == GB_EXTEND) pict = 2;
        else if ((pict == 1 || pict == 2) && next == GB_ZWJ) pict = 3;
        else if (next != GB_EXTEND && next != GB_ZWJ) pict = 0;
        prev = next;
        i += n;
    }
    return i - at;
}

// ---- arrays -------------------------------------------------------------

// The header of the block a payload pointer came from. Every payload in this
// runtime is allocated with its header immediately before it, so this is the
// same arithmetic tandem_alloc_extend_tail uses and needs no lookup.
static Block *block_before(void *payload) {
    return (Block *)((char *)payload - sizeof(Block));
}

// A write that can put a pointer into an array's payload. Called by every write
// path that stores a caller's Value; V_UNDEF and numbers are safe, because
// neither can be a pointer.
//
// The same call keeps BLOCK_KIND_STRINGS, which is the only fact here that is
// read back: the buffer is all strings while every value written into it has
// been one. An empty buffer becomes one on its first string (`a->len` is still
// the count of elements written, because this runs before the store and before
// the length moves), and any other value clears it for good -- the later writes
// have no way to know what came before.
#define ARR_PACKED 1u
#define ARR_PACK_MAX 16

static inline bool array_packed(const Arr *a) {
    return (a->flags & ARR_PACKED) != 0;
}

// The block whose kind says what the array holds. A packed array puts its
// payload directly after the header, so the header's own block is the one that
// carries the kind; every other array has a separate payload block.
static inline Block *array_block(Arr *a) {
    return array_packed(a) ? block_before(a) : block_before(a->data);
}

static void array_payload_write(Arr *a, Value v) {
    Block *b = array_block(a);
    if (is_str(v)) {
        // A string is a pointer, so a buffer the compiler proved numeric is not
        // one any more. A buffer that is all strings stays all strings, and an
        // empty one becomes one.
        if (b->kind == BLOCK_KIND_NUMBERS) b->kind = BLOCK_KIND_BYTES;
        if (a->len == 0 && b->kind == BLOCK_KIND_BYTES)
            b->kind = BLOCK_KIND_STRINGS;
        return;
    }
    if (!is_num(v) && v != V_UNDEF) b->kind = BLOCK_KIND_BYTES;
    if (b->kind == BLOCK_KIND_STRINGS) b->kind = BLOCK_KIND_BYTES;
}

// A packed array's block cut straight from the arena. A matrix row is one of
// these per row per round, so the common case is answered here without a call
// into the allocator: nothing waits in its exact-size free bin, no collection
// is due, and the bump chunk has room. Every other case returns false and the
// caller takes the general path.
//
// Keep this small: the exported constructors below are wrappers around it, and
// the compiler inlines a wrapper into its caller only while it stays cheap to
// inline. The slow path is a call that stays cold.
static inline bool array_packed_bump(size_t cap, bool numbers, Value *out) {
    if (cap > ARR_PACK_MAX) return false;
    if (cap < 4) cap = 4;
    size_t size = tdm_array_packed_bytes(cap);
    size_t bin = size / 8u;
    if (!gc_enabled || gc_allocated >= gc_threshold || bin >= GC_EXACT_BINS ||
        free_exact[bin] ||
        (size_t)(arena_end - arena_ptr) < size + sizeof(Block))
        return false;
    Block *b = (Block *)arena_ptr;
    note_block_start(chunks, (char *)b);
    b->size = (uint32_t)size;
    b->mark = 0;
    b->magic = BLOCK_MAGIC ^ b->size;
    arena_ptr += size + sizeof(Block);
    gc_allocated += size;
    stat_alloc_calls++;
    stat_alloc_bytes += size;
    Arr *a = (Arr *)(b + 1);
    a->h.tag = T_ARR;
    a->h.size = sizeof(Arr);
    a->len = 0;
    a->cap = (uint32_t)cap;
    a->flags = ARR_PACKED;
    a->data = (Value *)((char *)a + sizeof(Arr));
    if (numbers) {
        b->kind = BLOCK_KIND_NUMBERS;
    } else {
        memset(a->data, 0, cap * sizeof(Value));
        b->kind = BLOCK_KIND_STRINGS;
    }
    *out = ptr_value(a);
    return true;
}

static Value array_new_typed(size_t cap, bool numbers) {
    tandem_census_add(SITE_ARRAY_NEW, cap * sizeof(Value));
    if (cap < 4) cap = 4;
    if (cap <= ARR_PACK_MAX) {
        // Header and payload share one block, so a small array costs one
        // allocation and one block for the collector instead of two. The
        // non-numeric case zeroes the tail so the collector may scan the whole
        // block safely; a numeric block is skipped, and any write that could put
        // a pointer in changes the kind before the collector next sees it.
        Arr *a = (Arr *)tandem_alloc(tdm_array_packed_bytes(cap));
        a->h.tag = T_ARR;
        a->h.size = sizeof(Arr);
        a->len = 0;
        a->cap = (uint32_t)cap;
        a->flags = ARR_PACKED;
        a->data = (Value *)((char *)a + sizeof(Arr));
        Block *b = block_before(a);
        if (numbers) {
            b->kind = BLOCK_KIND_NUMBERS;
        } else {
            memset(a->data, 0, cap * sizeof(Value));
            b->kind = BLOCK_KIND_STRINGS;
        }
        return ptr_value(a);
    }
    Arr *a = (Arr *)tandem_alloc(sizeof(Arr));
    a->h.tag = T_ARR;
    a->h.size = sizeof(Arr);
    a->len = 0;
    a->cap = (uint32_t)cap;
    a->flags = 0;
    a->data = (Value *)tandem_alloc(tdm_array_buffer_bytes(cap));
    array_block(a)->kind = numbers ? BLOCK_KIND_NUMBERS : BLOCK_KIND_STRINGS;
    return ptr_value(a);
}

// Both constructors are small enough to inline into their callers and are
// marked so: a matrix row builds one per row per round, and the call around
// the bump path was the difference between the fast path and a plain
// allocation.
__attribute__((always_inline))
Value tandem_array_new(size_t cap) {
    Value out;
    if (array_packed_bump(cap, false, &out)) return out;
    return array_new_typed(cap, false);
}

// The same array for an array the compiler proved holds numbers: its payload is
// flagged so the collector can skip it.
__attribute__((always_inline))
Value tandem_array_new_numbers(size_t cap) {
    Value out;
    if (array_packed_bump(cap, true, &out)) return out;
    return array_new_typed(cap, true);
}

// A numeric matrix the compiler recognised while emitting a row loop: `rows`
// rows of `cols` zeroes, each row a numeric array, carved in one pass from the
// arena when it has room. Returns 0 when the counts are not whole and
// non-negative, or when the slab does not fit, and the emitter then runs the
// general loop it recognised.
Value tandem_matrix_new(double rows_d, double cols_d, double fill_d) {
    if (!(rows_d >= 0.0) || !(cols_d >= 0.0)) return 0;
    if (rows_d != (double)(long long)rows_d ||
        cols_d != (double)(long long)cols_d)
        return 0;
    size_t rows = (size_t)rows_d, cols = (size_t)cols_d;
    if (rows > (1u << 22) || cols > (1u << 22)) return 0;
    Value outer = array_new_typed(rows, false);
    Arr *o = as_arr(outer);
    o->len = (uint32_t)rows;
    size_t cap = cols < 4 ? 4 : cols;
    bool packed = cap <= ARR_PACK_MAX;
    size_t row_size = (sizeof(Arr) + cap * sizeof(Value) + 7u) & ~(size_t)7u;
    size_t head_size = (sizeof(Arr) + 7u) & ~(size_t)7u;
    size_t payload_size = cap * sizeof(Value);
    size_t per_row = packed
                         ? sizeof(Block) + row_size
                         : sizeof(Block) + head_size + sizeof(Block) + payload_size;
    bool slab = gc_enabled && gc_allocated < gc_threshold &&
                (size_t)(arena_end - arena_ptr) >= per_row * rows;
    for (size_t i = 0; i < rows; i++) {
        Arr *ra;
        if (slab) {
            // One block for a packed row, two above the packed size: its
            // header, then its payload. Both are cut here so a row costs no
            // call into the allocator.
            Block *hb = (Block *)arena_ptr;
            note_block_start(chunks, (char *)hb);
            hb->size = (uint32_t)(packed ? row_size : head_size);
            hb->mark = 0;
            hb->magic = BLOCK_MAGIC ^ hb->size;
            hb->kind = packed ? BLOCK_KIND_NUMBERS : BLOCK_KIND_BYTES;
            arena_ptr += sizeof(Block) + hb->size;
            gc_allocated += hb->size;
            stat_alloc_calls++;
            stat_alloc_bytes += hb->size;
            ra = (Arr *)(hb + 1);
            ra->h.tag = T_ARR;
            ra->h.size = sizeof(Arr);
            ra->len = (uint32_t)cols;
            ra->cap = (uint32_t)cap;
            ra->flags = packed ? ARR_PACKED : 0u;
            if (packed) {
                ra->data = (Value *)((char *)ra + sizeof(Arr));
            } else {
                Block *db = (Block *)arena_ptr;
                note_block_start(chunks, (char *)db);
                db->size = (uint32_t)payload_size;
                db->mark = 0;
                db->magic = BLOCK_MAGIC ^ db->size;
                db->kind = BLOCK_KIND_NUMBERS;
                arena_ptr += sizeof(Block) + db->size;
                gc_allocated += db->size;
                stat_alloc_calls++;
                stat_alloc_bytes += db->size;
                ra->data = (Value *)(db + 1);
            }
        } else {
            Value rv = array_new_typed(cols, true);
            ra = as_arr(rv);
            ra->len = (uint32_t)cols;
        }
        if (fill_d == 0.0) {
            memset(ra->data, 0, cols * sizeof(Value));
        } else {
            Value fv;
            memcpy(&fv, &fill_d, sizeof fv);
            for (size_t j = 0; j < cols; j++) ra->data[j] = fv;
        }
        o->data[i] = ptr_value(ra);
    }
    return outer;
}

// A write from another translation unit: the array may be one the compiler
// flagged as numbers, and the value may be anything.
void tandem_array_note_write(Value arr, Value v) {
    array_payload_write(as_arr(arr), v);
}

// A checked build for the all-strings flag. With TANDEM_CHECK_STRINGS=1 in the
// environment, every path that can leave the flag true recounts the payload and
// aborts at the first element that is not a string, naming the site. A false
// flag is always safe and is never checked: it costs a join the fast loop.
//
// The recount is only for finding the write that lies -- it makes every push and
// every set walk its own elements -- so it is off unless asked for.
static int check_strings_mode = -1;

static bool check_strings_on(void) {
    if (check_strings_mode < 0) {
        const char *e = getenv("TANDEM_CHECK_STRINGS");
        check_strings_mode = (e && *e && *e != '0') ? 1 : 0;
    }
    return check_strings_mode == 1;
}

static void array_check_strings_slow(Arr *a, const char *site) {
    if (!check_strings_on()) return;
    if (array_block(a)->kind != BLOCK_KIND_STRINGS) return;
    for (uint32_t i = 0; i < a->len; i++) {
        if (!is_str(a->data[i])) {
            fprintf(stderr,
                    "Tandem: all-strings flag is stale after %s: element %u of "
                    "%u is not a string\n", site, i, a->len);
            abort();
        }
    }
}

// The checked build is off (mode 0) in every ordinary run, so the whole check
// is one predictable test at the call site and the recount stays out of line:
// a push, a fill and a set each carry this, and the call that kept it out of
// line was a measurable share of a matrix row's construction.
static inline void array_check_strings(Arr *a, const char *site) {
    if (check_strings_mode == 0) return;
    array_check_strings_slow(a, site);
}

// Whether every element written into an array so far is a string, and the way
// a path that writes elements without going through the write helpers says so.
// True is a promise about every element already in the array and every one the
// caller is about to write; false is always safe and costs a join the general
// loop. See BLOCK_KIND_STRINGS.
bool tandem_array_all_strings(Value arr) {
    array_check_strings(as_arr(arr), "join");
    // Trusted as of the literal fix in irgen: an array literal's elements are
    // stored straight into the payload, so the build of the literal is the one
    // place that had to say what it wrote, and now does. TANDEM_CHECK_STRINGS=1
    // recounts the payload at every write and at this read; a stale true is a
    // wrong answer, not a slow join, so it is checked rather than assumed.
    return array_block(as_arr(arr))->kind == BLOCK_KIND_STRINGS;
}

// What a reserved-append loop is about to write, said before it starts: 1 when
// every store in the loop is a string, 0 when any of them is not or when the
// compiler cannot see. The loop's stores go straight into the payload and never
// reach array_payload_write, so this is the only thing that tells the buffer
// what it is about to hold -- tandem_array_reserve_loop presupposes the call.
//
// A non-empty buffer keeps what it already says: strings added to a buffer of
// mixed values cannot make it all strings.
// A write the compiler knows is not a string. It clears the flag rather than
// asking again, because the store it is about to make bypasses the helper.
void tandem_array_forget_strings(Value arr) {
    Block *b = array_block(as_arr(arr));
    if (b->kind != BLOCK_KIND_STRINGS) return;
    b->kind = BLOCK_KIND_BYTES;
    array_check_strings(as_arr(arr), "forget-strings");
}

void tandem_array_note_loop_strings(Value arr, int strings) {
    Arr *a = as_arr(arr);
    array_check_strings(a, "loop-note");
    if (!strings) {
        tandem_array_set_all_strings(arr, false);
        return;
    }
    if (a->len == 0) tandem_array_set_all_strings(arr, true);
}

void tandem_array_set_all_strings(Value arr, bool all) {
    Block *b = array_block(as_arr(arr));
    if (all) {
        b->kind = BLOCK_KIND_STRINGS;
    } else if (b->kind == BLOCK_KIND_STRINGS) {
        b->kind = BLOCK_KIND_BYTES;
    }
}

// A write the compiler could not prove is a number -- through a variable whose
// static element type is wider than `number`. Clearing is one store; the array
// is then scanned like any other.
void tandem_array_forget_numbers(Value arr) {
    Arr *a = as_arr(arr);
    array_block(a)->kind = BLOCK_KIND_BYTES;
}

static void array_reserve(Arr *a, size_t want) {
    if (want <= a->cap) return;
    tandem_census_add(SITE_ARRAY_GROW, want * sizeof(Value));
    size_t cap = a->cap ? a->cap : 4;
    while (cap < want) cap *= 2;
    uint32_t kind = array_block(a)->kind;
    bool packed = array_packed(a);
    if (!packed) {
        // A loop that fills one array allocates nothing else, so its buffer is
        // the most recent block and can be extended where it lies: the doubling
        // copy disappears for the array a program is building.
        Value *grown = (Value *)tandem_alloc_extend_tail(
            a->data, (size_t)a->cap * sizeof(Value), cap * sizeof(Value));
        if (grown) {
            a->data = grown;
            a->cap = (uint32_t)cap;
            return;
        }
    }
    Value *data = (Value *)tandem_alloc(cap * sizeof(Value));
    memcpy(data, a->data, (size_t)a->len * sizeof(Value));
    block_before(data)->kind = kind;
    if (packed) {
        // The packed payload is no longer used; clear its pointer words so the
        // collector does not keep old strings alive through this header.
        if (kind != BLOCK_KIND_NUMBERS)
            memset(a->data, 0, (size_t)a->cap * sizeof(Value));
        a->flags &= ~ARR_PACKED;
        block_before(a)->kind = BLOCK_KIND_BYTES;
    }
    a->data = data;
    a->cap = (uint32_t)cap;
}

// Grows the buffer so `want` slots can be written without allocating again,
// which lets a caller move elements around with no collection in the middle.
void tandem_array_reserve(Value arr, size_t want) {
    array_reserve(as_arr(arr), want);
}

void tandem_array_push(Value arr, Value v) {
    Arr *a = as_arr(arr);
    array_reserve(a, (size_t)a->len + 1);
    array_payload_write(a, v);
    a->data[a->len++] = v;
    array_check_strings(a, "push");
}

// The zero fill a row of zeroes is: `tandem_array_fill_loop` without the
// value argument, with the reservation tested inline instead of through a
// call, and the trip count computed without calling the C library for the
// spans a fill loop uses. A matrix row takes this path once per row.
__attribute__((always_inline))
int tandem_array_fill_zero(Value arr, double from, double to, int inclusive) {
    double span = to - from;
    if (!(span == span)) return 1; // NaN: no iterations
    if (inclusive ? span >= 16777216.0 : span > 16777216.0) return 0;
    if (inclusive ? span < -1.0 : span <= 0.0) return 1;
    long long count;
    if (true) {
        // Whole and fractional spans alike, without a call to the C library:
        // truncate, then correct toward minus infinity (inclusive) or plus
        // infinity (exclusive) with one comparison.
        long long k = (long long)span;
        if (inclusive)
            count = k + ((double)k > span ? 0 : 1);
        else
            count = k + ((double)k < span ? 1 : 0);
    } else if (inclusive) {
        count = (long long)(floor(span) + 1.0);
    } else {
        count = (long long)ceil(span);
    }
    if (count <= 0) return 1; // no iterations, and NaN is no iterations
    if (count > 16777216) return 0;
    Arr *a = as_arr(arr);
    size_t n = (size_t)count;
    size_t start = a->len;
    if (a->cap < start + n) array_reserve(a, start + n);
    Block *b = array_block(a);
    if (b->kind == BLOCK_KIND_STRINGS) b->kind = BLOCK_KIND_BYTES;
    memset(a->data + start, 0, n * sizeof(Value));
    a->len = (uint32_t)(start + n);
    array_check_strings(a, "fill");
    return 1;
}

// `for (let i = from; i < to; i++) arr.push(v)` -- a body that does nothing but
// append one iteration-invariant value -- appends it `to - from` times. This
// does that with one reservation and a fill rather than a call per element, and
// is the one shape C pays a `calloc` for: a matrix row built in a loop costs
// about ten instructions a slot through `push` and about one through `memset`.
//
// Returns 0 when the caller must run the loop itself, which happens only when
// the trip count is too large to be a sane single allocation; every other case
// is done here. `inclusive` is `<=` rather than `<`, and `from` is whole, so
// the count is exact for fractional bounds too: `i <= 2.5` appends three times.
int tandem_array_fill_loop(Value arr, Value v, Value from_v, Value to_v,
                           int inclusive) {
    if (v == 0)
        return tandem_array_fill_zero(arr, to_double(from_v), to_double(to_v),
                                      inclusive);
    double from = to_double(from_v), to = to_double(to_v);
    double count = inclusive ? floor(to - from) + 1.0 : ceil(to - from);
    if (!(count > 0)) return 1; // no iterations, and NaN is no iterations
    if (count > 16777216.0) return 0;
    Arr *a = as_arr(arr);
    size_t n = (size_t)count;
    size_t start = a->len;
    array_reserve(a, start + n);
    if (v == 0) {
        // +0.0 is an all-zero word, so a row of zeroes is a memset -- which no
        // write helper sees, so an array that was all strings stops saying so.
        tandem_array_set_all_strings(arr, false);
        memset(a->data + start, 0, n * sizeof(Value));
    } else {
        array_payload_write(a, v);
        for (size_t i = 0; i < n; i++) a->data[start + i] = v;
    }
    a->len = (uint32_t)(start + n);
    array_check_strings(a, "fill");
    return 1;
}

// The reservation half of `tandem_array_fill_loop`, for a loop that appends a
// value it computes rather than one constant: the caller reserves the whole
// trip count up front, so the loop's own stores cannot find the buffer full and
// each one is a store and a length write with no test and no call.
//
// Returns 1 when the caller may run its fast loop -- the capacity is there, or
// there are no iterations at all -- and 0 when the count is too large to be one
// allocation, in which case the caller runs the loop as written.
// The reservation for a loop whose stores bypass the write helper: the caller
// must have said what the loop writes with tandem_array_note_loop_strings, and
// the only caller is the compiler, which emits both.
int tandem_array_reserve_loop(Value arr, Value from_v, Value to_v, int inclusive) {
    double from = to_double(from_v), to = to_double(to_v);
    double count = inclusive ? floor(to - from) + 1.0 : ceil(to - from);
    if (!(count > 0)) return 1; // no iterations, and NaN is no iterations
    if (count > 16777216.0) return 0;
    Arr *a = as_arr(arr);
    size_t want = (size_t)a->len + (size_t)count;
    array_reserve(a, want);
    // The loop's stores have no test left, so the room has to be verified here
    // rather than assumed: if the capacity did not reach len + count, answering
    // 0 sends the loop back to `push`, which grows as it goes. A short
    // reservation is not a slow store on this runtime, it is a write past the
    // buffer -- and arrays come out of a large arena, so the write lands in
    // mapped memory and corrupts silently instead of faulting.
    if (a->cap < want) return 0;
    return 1;
}

// The `...rest` of an array pattern: a copy of the tail starting at `from`.
Value tandem_array_rest(Value arr, int from) {
    Arr *a = as_arr(arr);
    if (from < 0) from = 0;
    size_t n = (size_t)from < a->len ? a->len - (size_t)from : 0;
    Value out = tandem_array_new(n ? n : 4);
    for (size_t i = 0; i < n; i++) tandem_array_push(out, a->data[from + i]);
    return out;
}

double tandem_array_length(Value arr) {
    return (double)as_arr(arr)->len;
}

// Unchecked accessors, for the runtime's own indices, which it has already
// bounded. The `a[i]` operators go through tandem_index_get and
// tandem_index_set below, which panic outside 0..length-1.
Value tandem_array_get(Value arr, double index) {
    Arr *a = as_arr(arr);
    if (index < 0 || index >= (double)a->len) return V_UNDEF;
    return a->data[(size_t)index];
}

void tandem_array_set(Value arr, double index, Value v) {
    Arr *a = as_arr(arr);
    if (index < 0) return;
    size_t i = (size_t)index;
    array_reserve(a, i + 1);
    // The holes below `i` are undefined rather than strings, and no write helper
    // sees them, so an array that was all strings says it no longer is.
    if (i > a->len) tandem_array_set_all_strings(arr, false);
    for (size_t k = a->len; k < i; k++) a->data[k] = V_UNDEF;
    array_payload_write(a, v);
    a->data[i] = v;
    if (i >= a->len) a->len = (uint32_t)(i + 1);
    array_check_strings(a, "set");
}

// ---- errors -------------------------------------------------------------

const char *tandem_value_type_name(Value v) {
    if (is_num(v)) return "number";
    if (is_sstr(v)) return "string";
    if (is_imm(v)) {
        switch (imm_code(v)) {
            case 0:
            case 1: return "boolean";
            case 2: return "null";
            case 3: return "undefined";
            default: return "object";
        }
    }
    switch (((Obj *)to_ptr(v))->tag) {
        case T_STR: return "string";
        case T_ARR: return "array";
        case T_FN:
        case T_BOUND:
        case T_MBOUND:
        case T_PARTIAL: return "function";
        case T_CORO: return "coroutine";
        case T_PROMISE: return "promise";
        case T_CLASS: return "class";
        case T_INST: return tandem_class_name_of(v);
        case T_MANUAL: return "buffer";
        case T_WORD: return "word";
        case T_RESULT: return "object";
        case T_CELL: return "object";
        default: return "object";
    }
}

// Writes the source location the compiler itself prints, "<file>:<line>:<col>: ".
// A panic passes the span it was given; with none, the statement the program
// is on supplies it. Outside a generated program there is no file, and the
// prefix degrades to "tandem: ".
void tandem_where(FILE *to, int line, int col) {
    const char *file = tandem_here_file ? tandem_here_file : "tandem";
    if (line <= 0) {
        line = tandem_here_line;
        col = tandem_here_col;
    }
    if (line > 0)
        fprintf(to, "%s:%d:%d: ", file, line, col);
    else
        fprintf(to, "%s: ", file);
}

void tandem_where_exception(FILE *to) {
    if (tandem_exc_line > 0) {
        const char *file = tandem_exc_file ? tandem_exc_file : "tandem";
        fprintf(to, "%s:%d:%d: ", file, tandem_exc_line, tandem_exc_col);
        return;
    }
    tandem_where(to, 0, 0);
}

// ---- the path that reached a failed assertion ----------------------------
//
// A program that calls `assert` keeps one entry per function in flight: the
// call site the caller wrote, and the callee's name. Generated code pushes at
// entry and pops on every exit, so the stack is balanced across returns and
// across an exception that unwinds through its own function. Programs that
// never assert emit neither call.

// A frame of the shadow stack. Generated code allocates one in the function's
// own frame and hands it here, so the chain lives on the coroutine's stack:
// a suspended coroutine keeps exactly the frames it is inside, and no other
// coroutine can walk into them. The head is per coroutine, not per thread,
// because coroutines interleave.
struct Frame {
    const char *name;
    const char *file;
    int line;
    int col;
    Frame *prev;
};

// The top of the shadow stack. Generated code pushes and pops inline -- see the
// frame emission in the compiler -- so the head is a global the compiler
// defines, like `tandem_here_line`, and a coroutine switch saves and restores it
// beside the stack pointer: the frames are stack slots in the coroutine they
// belong to, so a suspended coroutine keeps exactly the frames it is inside.

// The call form, kept for the fallback emission a build can ask for with
// TANDEM_IR_FRAMES=0: a frame costs 131 instructions per constructor call this
// way, which is why generated code writes the same stores where they run.
void tandem_frame_push(Frame *f, const char *name) {
    f->name = name;
    f->file = tandem_here_file;
    f->line = tandem_here_line;
    f->col = tandem_here_col;
    f->prev = tandem_frame_top;
    tandem_frame_top = f;
}

void tandem_frame_pop(Frame *f) {
    assert(tandem_frame_top == f);
    if (tandem_frame_top == f) tandem_frame_top = f->prev;
}

// The same check, reached from the inline pop, so both emissions guard the
// chain behind the one flag: `assert` from <assert.h>, live in every build this
// tree makes because the runtime is compiled -O2 with no -DNDEBUG.
void tandem_frame_pop_mismatch(Frame *f) {
    assert(tandem_frame_top == f);
    if (tandem_frame_top == f) tandem_frame_top = f->prev;
}

size_t tandem_frame_trace(char *buf, size_t cap) {
    size_t used = 0;
    for (Frame *f = tandem_frame_top; f && used + 1 < cap; f = f->prev) {
        const char *name = f->name ? f->name : "anonymous";
        const char *file = f->file ? f->file : "tandem";
        int n;
        if (f->line > 0)
            n = snprintf(buf + used, cap - used, "\n  at %s (%s:%d:%d)", name, file,
                         f->line, f->col);
        else
            n = snprintf(buf + used, cap - used, "\n  at %s", name);
        if (n < 0) break;
        used += (size_t)n;
    }
    if (used >= cap) used = cap - 1;
    buf[used] = 0;
    return used;
}

static void fail_here(const char *message, int line, int col) {
    char trace[1024];
    tandem_frame_trace(trace, sizeof trace);
    if (tandem_current_coro && tandem_current_coro->promise) {
        char buf[2048];
        if (line > 0)
            snprintf(buf, sizeof buf, "%s (%d:%d)%s", message, line, col, trace);
        else
            snprintf(buf, sizeof buf, "%s%s", message, trace);
        tandem_fail_in_coro(buf);
        return;
    }
    tandem_where(stderr, line, col);
    fprintf(stderr, "%s%s\n", message, trace);
    fflush(stderr);
    exit(1);
}

void tandem_panic(const char *msg, int line, int col) {
    fail_here(msg, line, col);
}

void tandem_panic_value(const char *prefix, Value v, const char *suffix, int line,
                        int col) {
    char buf[512];
    snprintf(buf, sizeof buf, "%s%s%s", prefix, tandem_value_type_name(v),
             suffix);
    fail_here(buf, line, col);
}

void tandem_arity_error(const char *name, int min, int max, int got, int line,
                        int col) {
    char buf[256];
    if (got < min) {
        snprintf(buf, sizeof buf,
                 "'%s' expects at least %d argument%s but got %d", name, min,
                 min == 1 ? "" : "s", got);
    } else {
        snprintf(buf, sizeof buf,
                 "'%s' expects at most %d argument%s but got %d", name, max,
                 max == 1 ? "" : "s", got);
    }
    fail_here(buf, line, col);
}

// ---- type annotations ---------------------------------------------------

static void type_to_string_at(int32_t index, const AnnNode *anns,
                              const int32_t *params, char *buf, size_t cap) {
    if (index < 0) {
        snprintf(buf, cap, "any");
        return;
    }
    const AnnNode *n = &anns[index];
    switch (n->kind) {
        case A_NUMBER: snprintf(buf, cap, "f64"); break;
        case A_I8: snprintf(buf, cap, "i8"); break;
        case A_U8: snprintf(buf, cap, "u8"); break;
        case A_I16: snprintf(buf, cap, "i16"); break;
        case A_U16: snprintf(buf, cap, "u16"); break;
        case A_I32: snprintf(buf, cap, "i32"); break;
        case A_U32: snprintf(buf, cap, "u32"); break;
        case A_I64: snprintf(buf, cap, "i64"); break;
        case A_U64: snprintf(buf, cap, "u64"); break;
        case A_WORD: snprintf(buf, cap, "word"); break;
        case A_BUFFER: snprintf(buf, cap, "buffer"); break;
        case A_CHAR: snprintf(buf, cap, "char"); break;
        case A_PTR: snprintf(buf, cap, "ptr"); break;
        case A_STRING: snprintf(buf, cap, "string"); break;
        case A_BOOLEAN: snprintf(buf, cap, "boolean"); break;
        case A_VOID: snprintf(buf, cap, "void"); break;
        case A_NULL: snprintf(buf, cap, "null"); break;
        case A_UNDEFINED: snprintf(buf, cap, "undefined"); break;
        case A_ANY: snprintf(buf, cap, "any"); break;
        case A_ARRAY: {
            char inner[256];
            type_to_string_at(n->a, anns, params, inner, sizeof inner);
            snprintf(buf, cap, "%s[]", inner);
            break;
        }
        case A_UNION: {
            size_t at = 0;
            buf[0] = 0;
            for (int32_t i = 0; i < n->b; i++) {
                char inner[256];
                type_to_string_at(anns[n->a + i].a, anns, params, inner, sizeof inner);
                at += (size_t)snprintf(buf + at, cap - at, "%s%s",
                                       i ? " | " : "", inner);
                if (at >= cap) break;
            }
            break;
        }
        case A_FN: {
            if (n->b == 0 && n->pad < 0) {
                snprintf(buf, cap, "fn");
                break;
            }
            size_t at = 0;
            at += (size_t)snprintf(buf + at, cap - at, "(");
            for (int32_t i = 0; i < n->b && at < cap; i++) {
                char inner[256];
                type_to_string_at(params[n->a + i], anns, params, inner, sizeof inner);
                at += (size_t)snprintf(buf + at, cap - at, "%s%s", i ? ", " : "",
                                       inner);
            }
            char ret[256];
            type_to_string_at(n->pad, anns, params, ret, sizeof ret);
            snprintf(buf + at, cap - at, ") => %s", ret);
            break;
        }
        case A_CLASS: {
            void *ref = tandem_classrefs[n->a];
            uint64_t cls = ref ? *(uint64_t *)ref : 0;
            snprintf(buf, cap, "%s", is_class(cls) ? tandem_class_name_of(cls) : "class");
            break;
        }
        case A_INTERFACE:
            snprintf(buf, cap, "%s",
                     tandem_ifacenames[n->a] ? tandem_ifacenames[n->a] : "interface");
            break;
        case A_OBJECT: {
            char inner[256];
            type_to_string_at(n->a, anns, params, inner, sizeof inner);
            snprintf(buf, cap, "Record<string, %s>", inner);
            break;
        }
        default: snprintf(buf, cap, "?"); break;
    }
}

static void type_to_string(int32_t index, char *buf, size_t cap) {
    type_to_string_at(index, tandem_anns, tandem_annparams, buf, cap);
}

// Whether a value fits an integer annotation: whole, finite and inside the
// type's range. The value is a double, which holds every integer up to 2^53
// exactly, so the widest widths are enforced in that window and no further --
// an i64 slot cannot tell 2^60 from its neighbour, and pretending otherwise
// would be a silent wrong answer rather than a limit. See the docs for why.
static bool int_in_range(double d, int bits, bool is_signed) {
    if (!isfinite(d) || d != floor(d)) return false;
    double exact = ldexp(1.0, 53);
    if (is_signed) {
        if (d < -exact || d > exact) return false;
        if (bits >= 64) return true;
        double lim = ldexp(1.0, bits - 1);
        return d >= -lim && d <= lim - 1;
    }
    if (d < 0 || d > exact) return false;
    if (bits >= 64) return true;
    double lim = ldexp(1.0, bits);
    return d <= lim - 1;
}

static bool is_integer_ann(Value v, int bits, bool is_signed) {
    return is_num(v) && int_in_range(to_double(v), bits, is_signed);
}

// `char` is one Unicode scalar, which this tree stores as the string holding it.
// A value of another length is not a char, and neither is a byte pretending to
// be one: the check is on code points, not bytes.
static bool is_char_value(Value v) {
    if (!is_str(v)) return false;
    return tandem_str_cp_length(v) == 1;
}

static bool is_callable(Value v) {
    if (!is_ptr(v)) return false;
    uint32_t tag = ((Obj *)to_ptr(v))->tag;
    return tag == T_FN || tag == T_BOUND || tag == T_MBOUND;
}

static bool matches_fn(Value v, const AnnNode *n) {
    if (!is_callable(v)) return false;
    if (n->b == 0) return true; // bare `fn`
    if (!is_ptr(v) || ((Obj *)to_ptr(v))->tag != T_FN) return false;
    Fn *f = as_fn(v);
    // Arity tolerance: a function with fewer parameters fits a type with
    // more, and extra arguments are ignored. It must still be callable with
    // the expected number: every required parameter has to fit.
    return (int32_t)f->min_args <= n->b;
}

// The structural half of an interface annotation: a plain object carries every
// member the interface declares, each holding what its annotation says. This is
// what the checker proved when it let the call through, so the door has to
// accept the same value -- an interface-annotated parameter of a method, an
// arrow or a constructor is checked here on every call, and only the class
// route answered before.
//
// A member typed by a bare type parameter carries no annotation (-1) and
// anything satisfies it. An optional member may be absent, but a `method`
// member is a field holding a function, which is how the checker reads one.
static bool iface_shape_ok(Value v, int32_t id) {
    if (!is_objmap(v)) return false;
    const IfaceMemRange *range = &tandem_ifacerange[id];
    for (int32_t i = 0; i < range->count; i++) {
        const IfaceMemNode *m = &tandem_ifacemems[range->start + i];
        if (!tandem_objmap_has(v, m->name)) {
            if (m->flags & IFACE_MEM_OPTIONAL) continue;
            return false;
        }
        Value got = tandem_objmap_get(v, m->name, 0, 0);
        if (m->flags & IFACE_MEM_METHOD) {
            if (!is_callable(got)) return false;
        } else if (m->ann >= 0 && !tandem_is(got, m->ann)) {
            return false;
        }
    }
    return true;
}

static bool tandem_is_at(Value v, int32_t index, const AnnNode *anns,
                         const int32_t *params) {
    if (index < 0) return true;
    const AnnNode *n = &anns[index];
    switch (n->kind) {
        case A_ANY:
            return true;
        case A_NUMBER:
            return is_num(v);
        case A_I8:
            return is_integer_ann(v, 8, true);
        case A_U8:
            return is_integer_ann(v, 8, false);
        case A_I16:
            return is_integer_ann(v, 16, true);
        case A_U16:
            return is_integer_ann(v, 16, false);
        case A_I32:
            return is_integer_ann(v, 32, true);
        case A_U32:
            return is_integer_ann(v, 32, false);
        case A_I64:
            return is_integer_ann(v, 64, true);
        case A_U64:
            return is_integer_ann(v, 64, false);
        case A_WORD:
            return is_word_value(v);
        case A_BUFFER:
            return is_manual(v);
        case A_CHAR:
            return is_char_value(v);
        case A_PTR:
            return v == V_NULL ||
                   (is_ptr(v) && ((Obj *)to_ptr(v))->tag == T_FOREIGN);
        case A_STRING:
            return is_str(v);
        case A_BOOLEAN:
            return v == V_TRUE || v == V_FALSE;
        case A_VOID:
        case A_UNDEFINED:
            return v == V_UNDEF;
        case A_NULL:
            return v == V_NULL;
        case A_ARRAY: {
            if (!is_arr(v)) return false;
            Arr *a = as_arr(v);
            for (uint32_t i = 0; i < a->len; i++) {
                if (!tandem_is_at(a->data[i], n->a, anns, params)) return false;
            }
            return true;
        }
        case A_UNION: {
            for (int32_t i = 0; i < n->b; i++) {
                if (tandem_is_at(v, anns[n->a + i].a, anns, params)) return true;
            }
            return false;
        }
        case A_FN:
            return matches_fn(v, n);
        case A_CLASS: {
            void *ref = tandem_classrefs[n->a];
            if (!ref) return false;
            return tandem_instanceof(v, *(uint64_t *)ref);
        }
        case A_INTERFACE: {
            if (is_inst(v)) {
                for (Value c = as_inst(v)->klass; is_class(c);
                     c = as_class(c)->parent) {
                    Class *k = as_class(c);
                    for (uint32_t i = 0; i < k->nifaces; i++) {
                        if (k->ifaces[i] == n->a) return true;
                    }
                }
            }
            return iface_shape_ok(v, n->a);
        }
        case A_OBJECT: {
            if (!is_objmap(v)) return false;
            ObjMap *m = (ObjMap *)to_ptr(v);
            for (uint32_t i = 0; i < m->len; i++) {
                if (!tandem_is(m->vals[i], n->a)) return false;
            }
            return true;
        }
        default:
            return false;
    }
}

bool tandem_is(Value v, int32_t index) {
    return tandem_is_at(v, index, tandem_anns, tandem_annparams);
}

bool tandem_is_rt(Value v, int32_t index, const AnnNode *anns, const int32_t *params) {
    return tandem_is_at(v, index, anns, params);
}

static void type_error_at(const char *what, Value v, int32_t ann,
                          const AnnNode *anns, const int32_t *params, int line,
                          int col) {
    char type[512];
    type_to_string_at(ann, anns, params, type, sizeof type);
    char buf[1024];
    if (ann >= 0 && anns[ann].kind >= A_I8 &&
        anns[ann].kind <= A_U64 && is_num(v)) {
        double d = to_double(v);
        Str *text = str_view(tandem_str_from_double(d));
        snprintf(buf, sizeof buf, "Type error: %s expects %s but the value %.*s is out of range",
                 what, type, (int)text->len, text->data);
    } else if (ann >= 0 && anns[ann].kind == A_CHAR && is_str(v)) {
        snprintf(buf, sizeof buf,
                 "Type error: %s expects char but the text is %d code points, not one",
                 what, (int)tandem_str_cp_length(v));
    } else {
        snprintf(buf, sizeof buf, "Type error: %s expects %s but got %s", what, type,
                 tandem_value_type_name(v));
    }
    fail_here(buf, line, col);
}

void tandem_type_error(const char *what, Value v, int32_t ann, int line,
                       int col) {
    type_error_at(what, v, ann, tandem_anns, tandem_annparams, line, col);
}

void tandem_type_error_rt(const char *what, Value v, int32_t ann,
                          const AnnNode *anns, const int32_t *params, int line,
                          int col) {
    type_error_at(what, v, ann, anns, params, line, col);
}

// ---- truthiness and arithmetic -----------------------------------------

bool tandem_truthy(Value v) {
    if (is_num(v)) {
        double d = to_double(v);
        return d != 0.0 && d == d;
    }
    if (is_imm(v)) {
        uint64_t c = imm_code(v);
        return c == 1 || c >= 16;
    }
    if (is_sstr(v)) return sstr_byte_len(v) != 0;
    Obj *o = (Obj *)to_ptr(v);
    if (o->tag == T_STR) return ((Str *)o)->len != 0;
    if (o->tag == T_WORD) return ((WordBox *)o)->bits != 0;
    return true;
}

double tandem_to_number(Value v, const char *what, int line, int col) {
    if (is_num(v)) return to_double(v);
    char buf[256];
    snprintf(buf, sizeof buf, "Type error: expected a number for %s but got ",
             what);
    tandem_panic_value(buf, v, "", line, col);
    return 0;
}

#define NEED_NUM(op, a, b)                                                    \
    if (!is_num(a)) {                                                         \
        char m[128];                                                          \
        snprintf(m, sizeof m,                                                 \
                 "Type error: expected a number for '%s' but got ", op);      \
        tandem_panic_value(m, a, "", line, col);                              \
    }                                                                         \
    if (!is_num(b)) {                                                         \
        char m[128];                                                          \
        snprintf(m, sizeof m,                                                 \
                 "Type error: expected a number for '%s' but got ", op);      \
        tandem_panic_value(m, b, "", line, col);                              \
    }

Value tandem_add(Value a, Value b, int line, int col) {
    if (is_word_value(a) && is_word_value(b)) return tandem_word_add(a, b);
    if (is_num(a) && is_num(b)) return from_double(to_double(a) + to_double(b));
    if (is_str(a) || is_str(b)) return tandem_str_concat(a, b);
    NEED_NUM("+", a, b)
    return from_double(to_double(a) + to_double(b));
}

Value tandem_sub(Value a, Value b, int line, int col) {
    if (is_word_value(a) && is_word_value(b)) return tandem_word_sub(a, b);
    NEED_NUM("-", a, b)
    return from_double(to_double(a) - to_double(b));
}

Value tandem_mul(Value a, Value b, int line, int col) {
    if (is_word_value(a) && is_word_value(b)) return tandem_word_mul(a, b);
    NEED_NUM("*", a, b)
    return from_double(to_double(a) * to_double(b));
}

Value tandem_div(Value a, Value b, int line, int col) {
    if (is_word_value(a) && is_word_value(b)) return tandem_word_div(a, b, line, col);
    NEED_NUM("/", a, b)
    return from_double(to_double(a) / to_double(b));
}

Value tandem_mod(Value a, Value b, int line, int col) {
    if (is_word_value(a) && is_word_value(b)) return tandem_word_mod(a, b, line, col);
    NEED_NUM("%", a, b)
    return from_double(fmod(to_double(a), to_double(b)));
}

// Bitwise operators use JavaScript/C 32-bit semantics: the operands are
// converted with ToInt32, the operation runs on the 32-bit value, and the
// result is a number again.
static uint32_t bit_uint32(Value v) {
    double d = tandem_to_number(v, "bitwise operand", 0, 0);
    if (!isfinite(d) || d == 0) return 0;
    double t = trunc(d);
    double m = fmod(t, 4294967296.0);
    if (m < 0) m += 4294967296.0;
    return (uint32_t)m;
}

Value tandem_band(Value a, Value b) {
    if (is_word_value(a) && is_word_value(b)) return tandem_word_and(a, b);
    return from_double((double)(int32_t)(bit_uint32(a) & bit_uint32(b)));
}
Value tandem_bor(Value a, Value b) {
    if (is_word_value(a) && is_word_value(b)) return tandem_word_or(a, b);
    return from_double((double)(int32_t)(bit_uint32(a) | bit_uint32(b)));
}
Value tandem_bxor(Value a, Value b) {
    if (is_word_value(a) && is_word_value(b)) return tandem_word_xor(a, b);
    return from_double((double)(int32_t)(bit_uint32(a) ^ bit_uint32(b)));
}
Value tandem_shl(Value a, Value b) {
    if (is_word_value(a) && is_word_value(b)) return tandem_word_shl(a, b);
    return from_double((double)(int32_t)(bit_uint32(a) << (bit_uint32(b) & 31)));
}
Value tandem_shr(Value a, Value b) {
    if (is_word_value(a) && is_word_value(b)) return tandem_word_shr(a, b);
    return from_double((double)((int32_t)bit_uint32(a) >> (bit_uint32(b) & 31)));
}
Value tandem_ushr(Value a, Value b) {
    if (is_word_value(a) && is_word_value(b)) return tandem_word_shr(a, b);
    return from_double((double)(bit_uint32(a) >> (bit_uint32(b) & 31)));
}
Value tandem_bnot(Value a) {
    if (is_word_value(a)) return tandem_word_not(a);
    return from_double((double)(~(int32_t)bit_uint32(a)));
}

// `key in object`: presence, not the value. A missing object key reads as
// undefined, so this is how a program asks whether it exists.
Value tandem_in(Value key, Value obj, int line, int col) {
    if (is_objmap(obj)) {
        Value ks = tandem_str_from_value(key);
        return tandem_objmap_has(obj, str_view(ks)->data) ? V_TRUE : V_FALSE;
    }
    if (is_inst(obj) || is_class(obj)) {
        Value ks = tandem_str_from_value(key);
        return tandem_obj_has(obj, str_view(ks)->data) ? V_TRUE : V_FALSE;
    }
    if (is_arr(obj)) {
        double idx;
        if (is_num(key)) {
            idx = to_double(key);
        } else if (is_str(key)) {
            Str *s = str_view(key);
            char buf[64];
            if (s->len == 0 || s->len >= sizeof buf) {
                char msg[128];
                snprintf(msg, sizeof msg,
                         "Type error: the left operand of 'in' for an array must be an index");
                fail_here(msg, line, col);
            }
            memcpy(buf, s->data, s->len);
            buf[s->len] = 0;
            char *end = NULL;
            idx = strtod(buf, &end);
            if (end != buf + s->len) {
                char msg[128];
                snprintf(msg, sizeof msg,
                         "Type error: the left operand of 'in' for an array must be an index");
                fail_here(msg, line, col);
            }
        } else {
            char msg[128];
            snprintf(msg, sizeof msg,
                     "Type error: the left operand of 'in' for an array must be a number");
            fail_here(msg, line, col);
            return V_UNDEF;
        }
        double len = tandem_array_length(obj);
        bool found = idx >= 0 && idx < len && idx == floor(idx);
        return found ? V_TRUE : V_FALSE;
    }
    char buf[128];
    snprintf(buf, sizeof buf,
             "Type error: the right operand of 'in' must be an object or array");
    fail_here(buf, line, col);
    return V_UNDEF;
}

static Value compare(const char *op, Value a, Value b, int line, int col,
                     double (*fn)(double, double)) {
    if (is_word_value(a) && is_word_value(b)) {
        int32_t c = tandem_word_cmp(a, b);
        if (op[0] == '<') {
            if (op[1] == '=') return c <= 0 ? V_TRUE : V_FALSE;
            return c < 0 ? V_TRUE : V_FALSE;
        }
        if (op[1] == '=') return c >= 0 ? V_TRUE : V_FALSE;
        return c > 0 ? V_TRUE : V_FALSE;
    }
    if (is_num(a) && is_num(b)) return fn(to_double(a), to_double(b)) ? V_TRUE : V_FALSE;
    if (is_str(a) && is_str(b)) {
        int c = tandem_str_cmp(a, b);
        if (op[0] == '<') {
            if (op[1] == '=') return c <= 0 ? V_TRUE : V_FALSE;
            return c < 0 ? V_TRUE : V_FALSE;
        }
        if (op[1] == '=') return c >= 0 ? V_TRUE : V_FALSE;
        return c > 0 ? V_TRUE : V_FALSE;
    }
    // A subscript past the end answers undefined, and every relational
    // comparison with undefined is false in the reference rather than a type
    // error -- `a[5] < b[5]` on two strings is false, not a throw, and a number
    // against undefined is false in both orders.
    if (a == V_UNDEF || b == V_UNDEF) return V_FALSE;
    char buf[256];
    snprintf(buf, sizeof buf, "Type error: cannot compare %s with %s",
             tandem_value_type_name(a), tandem_value_type_name(b));
    fail_here(buf, line, col);
    return V_FALSE;
}

static double lt(double a, double b) { return a < b; }
static double gt(double a, double b) { return a > b; }
static double le(double a, double b) { return a <= b; }
static double ge(double a, double b) { return a >= b; }

Value tandem_lt(Value a, Value b, int line, int col) {
    return compare("<", a, b, line, col, lt);
}
Value tandem_gt(Value a, Value b, int line, int col) {
    return compare(">", a, b, line, col, gt);
}
Value tandem_le(Value a, Value b, int line, int col) {
    return compare("<=", a, b, line, col, le);
}
Value tandem_ge(Value a, Value b, int line, int col) {
    return compare(">=", a, b, line, col, ge);
}

// ---- indexing, members, iteration --------------------------------------

// Arrays are bounds-checked at the indexing expression: a read or a write
// outside 0..length-1 is a range panic, with the location of the `a[i]` and
// both numbers in the message, the same contract a manual buffer follows.
// The inlined array read calls this directly; the dynamic paths below reach it
// through the same condition.
void tandem_array_index_panic(double index, double len, int line, int col) {
    char buf[192];
    if (index != index)
        snprintf(buf, sizeof buf, "Range error: array index is NaN (length %g)", len);
    else if (index == floor(index))
        snprintf(buf, sizeof buf,
                 "Range error: array index %g is out of bounds for an array of length %g",
                 index, len);
    else
        snprintf(buf, sizeof buf, "Range error: array index %g is not an integer (length %g)",
                 index, len);
    tandem_panic(buf, line, col);
}

static void check_array_index(Arr *a, double index, int line, int col) {
    double len = (double)a->len;
    if (!(index >= 0) || index >= len || index != floor(index))
        tandem_array_index_panic(index, len, line, col);
}

Value tandem_index_get(Value obj, Value index, int line, int col) {
    if (obj == V_NULL || obj == V_UNDEF) {
        char buf[128];
        snprintf(buf, sizeof buf, "Cannot index %s",
                 obj == V_NULL ? "null" : "undefined");
        fail_here(buf, line, col);
    }
    if (is_objmap(obj) && (is_str(index) || is_num(index))) {
        // Plain objects are keyed by strings; a number key is its text, like
        // JavaScript's obj[1] === obj["1"].
        Value ks = tandem_str_from_value(index);
        return tandem_objmap_get(obj, str_view(ks)->data, line, col);
    }
    if (!is_num(index)) {
    if (is_objmap(obj) && (is_str(index) || is_num(index))) {
        // Plain objects are keyed by strings; a number key is its text, like
        // JavaScript's obj[1] === obj["1"].
        Value ks = tandem_str_from_value(index);
        return tandem_objmap_get(obj, str_view(ks)->data, line, col);
    }
#ifndef TANDEM_ALLOC_TIER
    if (obj == HOST_ENV && is_str(index)) {
        const char *v = tandem_env_value(str_view(index)->data);
        return v ? tandem_str_new(v, strlen(v)) : V_UNDEF;
    }
#endif
        tandem_panic_value("Type error: expected a number for an index but got ",
                           index, "", line, col);
    }
    if (is_arr(obj)) {
        double i = to_double(index);
        check_array_index(as_arr(obj), i, line, col);
        return as_arr(obj)->data[(size_t)i];
    }
    if (is_str(obj)) return tandem_str_char(obj, to_double(index));
    tandem_panic_value("Type error: cannot index ", obj, "", line, col);
    return V_UNDEF;
}

// Bounds-check elision entry points for the own backend: the compiler proved
// the index a whole number inside the length before emitting the call. The
// checked paths remain the fallback for any receiver shape they do not own.
Value tandem_index_get_inbounds(Value obj, Value index, int line, int col) {
    if (is_arr(obj)) {
        double i = to_double(index);
        return as_arr(obj)->data[(size_t)i];
    }
    return tandem_index_get(obj, index, line, col);
}

void tandem_index_set_inbounds(Value obj, Value index, Value v, int line, int col) {
    if (is_arr(obj)) {
        double i = to_double(index);
        tandem_array_set(obj, i, v);
        return;
    }
    tandem_index_set(obj, index, v, line, col);
}

// `delete obj[index]`. Array slots become undefined but keep the length, like
// a hole in JavaScript; object-map keys are removed entirely.
Value tandem_delete_index(Value obj, Value index, int line, int col) {
    if (is_objmap(obj) && is_str(index)) {
        tandem_objmap_delete(obj, str_view(index)->data);
        return V_TRUE;
    }
    if (is_arr(obj) && is_num(index)) {
        Arr *a = as_arr(obj);
        double d = to_double(index);
        if (d >= 0 && d < (double)a->len) {
            // A hole is not a string, so the buffer stops being one.
            if (array_block(a)->kind == BLOCK_KIND_STRINGS)
                array_block(a)->kind = BLOCK_KIND_BYTES;
            a->data[(size_t)d] = V_UNDEF;
        }
        return V_TRUE;
    }
    tandem_panic_value("Type error: cannot delete an index of ", obj, "", line, col);
    return V_FALSE;
}

void tandem_index_set(Value obj, Value index, Value v, int line, int col) {
    if (is_str(obj)) fail_here("Cannot assign to a character of a string", line, col);
    if (is_objmap(obj) && (is_str(index) || is_num(index))) {
        Value ks = tandem_str_from_value(index);
        tandem_objmap_set(obj, str_view(ks)->data, v);
        return;
    }
    if (!is_arr(obj)) {
        char buf[128];
        snprintf(buf, sizeof buf, "Type error: cannot assign to an index of %s",
                 tandem_value_type_name(obj));
        fail_here(buf, line, col);
    }
    if (!is_num(index))
        tandem_panic_value("Type error: expected a number for an index but got ",
                           index, "", line, col);
    double i = to_double(index);
    check_array_index(as_arr(obj), i, line, col);
    tandem_array_set(obj, i, v);
}

typedef struct {
    const char *name;
    int id;
} MethodName;

static const MethodName str_methods[] = {
    {"toUpperCase", M_STR_UPPER}, {"toLowerCase", M_STR_LOWER},
    {"trim", M_STR_TRIM}, {"slice", M_STR_SLICE}, {"includes", M_STR_INCLUDES},
    {"startsWith", M_STR_STARTS}, {"endsWith", M_STR_ENDS},
    {"indexOf", M_STR_INDEXOF}, {"split", M_STR_SPLIT}, {"charAt", M_STR_CHARAT},
    {"charCodeAt", M_STR_CHARCODE}, {"replace", M_STR_REPLACE},
    {"repeat", M_STR_REPEAT}, {"concat", M_STR_CONCAT}, {"at", M_STR_AT},
    {"substr", M_STR_SUBSTR}, {"substring", M_STR_SUBSTRING},
    {"padStart", M_STR_PADSTART}, {"padEnd", M_STR_PADEND},
    {"trimStart", M_STR_TRIMSTART}, {"trimEnd", M_STR_TRIMEND},
    {"lastIndexOf", M_STR_LASTINDEXOF}, {"toString", M_STR_TOSTRING},
    {"toLocaleString", M_STR_TOLOCALESTRING},
    {"replaceAll", M_STR_REPLACEALL},
    {"match", M_STR_MATCH}, {"matchAll", M_STR_MATCH_ALL},
    {"byteLength", M_STR_BYTELENGTH}, {"codePoints", M_STR_CODEPOINTS},
    {"codePointAt", M_STR_CODEPOINTAT}, {"graphemes", M_STR_GRAPHEMES},
    // Names the dispatch below answers, listed here too: a call through a receiver
    // the compiler cannot resolve goes through this table, so a name missing from
    // it failed there while the typed call beside it worked.
    {"search", M_STR_SEARCH}, {"valueOf", M_STR_VALUEOF},
    {"trimLeft", M_STR_TRIMLEFT}, {"trimRight", M_STR_TRIMRIGHT},
    {"normalize", M_STR_NORMALIZE}, {"isWellFormed", M_STR_ISWELLFORMED},
    {"toWellFormed", M_STR_TOWELLFORMED},
    // The legacy HTML wrappers: deprecated in the reference and still called by
    // code that was ported from it, each one a tag around the receiver.
    {"anchor", M_STR_ANCHOR}, {"big", M_STR_BIG}, {"blink", M_STR_BLINK}, {"bold", M_STR_BOLD}, {"fixed", M_STR_FIXED}, {"fontcolor", M_STR_FONTCOLOR}, {"fontsize", M_STR_FONTSIZE}, {"italics", M_STR_ITALICS}, {"link", M_STR_LINK}, {"small", M_STR_SMALL}, {"strike", M_STR_STRIKE}, {"sub", M_STR_SUB}, {"sup", M_STR_SUP},
    {NULL, 0},
};

const char *tandem_str_method_name(int id) {
    for (int i = 0; str_methods[i].name; i++)
        if (str_methods[i].id == id) return str_methods[i].name;
    return "a string method";
}

static const MethodName num_methods[] = {
    {"toFixed", M_NUM_TOFIXED}, {"toString", M_NUM_TOSTRING},
    {"toPrecision", M_NUM_TOPRECISION}, {"toExponential", M_NUM_TOEXPONENTIAL},
    // valueOf is the value itself, the way the reference's is, and it is the one
    // name here the compiler has always answered and this table never did.
    {"valueOf", M_NUM_VALUEOF},
    {NULL, 0},
};

static const MethodName bool_methods[] = {
    {"toString", M_BOOL_TOSTRING},
    {"valueOf", M_BOOL_VALUEOF},
    {NULL, 0},
};

static const MethodName arr_methods[] = {
    {"push", M_ARR_PUSH}, {"pop", M_ARR_POP}, {"shift", M_ARR_SHIFT},
    {"unshift", M_ARR_UNSHIFT}, {"map", M_ARR_MAP}, {"filter", M_ARR_FILTER},
    {"reduce", M_ARR_REDUCE}, {"forEach", M_ARR_FOREACH}, {"join", M_ARR_JOIN},
    {"includes", M_ARR_INCLUDES}, {"indexOf", M_ARR_INDEXOF},
    {"slice", M_ARR_SLICE}, {"concat", M_ARR_CONCAT}, {"sort", M_ARR_SORT},
    {"reverse", M_ARR_REVERSE}, {"find", M_ARR_FIND}, {"some", M_ARR_SOME},
    {"every", M_ARR_EVERY}, {"at", M_ARR_AT}, {"flat", M_ARR_FLAT},
    {"fill", M_ARR_FILL}, {"flatMap", M_ARR_FLATMAP},
    {"splice", M_ARR_SPLICE}, {"copyWithin", M_ARR_COPYWITHIN},
    {"findIndex", M_ARR_FINDINDEX}, {"findLast", M_ARR_FINDLAST},
    {"findLastIndex", M_ARR_FINDLASTINDEX}, {"reduceRight", M_ARR_REDUCERIGHT},
    {"toLocaleString", M_ARR_TOLOCALESTRING},
    // The six names the compiler's table has carried since they landed and this
    // one never did, so a receiver whose type the checker cannot name could not
    // reach them: `const xs: any = [3, 1]; xs.toSorted()` stopped with "array has
    // no method 'toSorted'" while the typed call beside it answered. Every one of
    // them is dispatched already, so this is the whole of the edit.
    {"lastIndexOf", M_ARR_LASTINDEXOF}, {"toString", M_ARR_TOSTRING},
    {"toReversed", M_ARR_TOREVERSED}, {"toSorted", M_ARR_TOSORTED},
    {"toSpliced", M_ARR_TOSPLICED}, {"with", M_ARR_WITH},
    {NULL, 0},
};

static const MethodName math_methods[] = {
    {"floor", M_MATH_FLOOR}, {"ceil", M_MATH_CEIL}, {"round", M_MATH_ROUND},
    {"trunc", M_MATH_TRUNC}, {"abs", M_MATH_ABS}, {"sqrt", M_MATH_SQRT},
    {"asin", M_MATH_ASIN}, {"acos", M_MATH_ACOS}, {"atan", M_MATH_ATAN},
    {"atan2", M_MATH_ATAN2}, {"sinh", M_MATH_SINH}, {"cosh", M_MATH_COSH},
    {"tanh", M_MATH_TANH}, {"asinh", M_MATH_ASINH}, {"acosh", M_MATH_ACOSH},
    {"atanh", M_MATH_ATANH}, {"cbrt", M_MATH_CBRT}, {"hypot", M_MATH_HYPOT},
    {"log2", M_MATH_LOG2}, {"log10", M_MATH_LOG10}, {"log1p", M_MATH_LOG1P},
    {"expm1", M_MATH_EXPM1}, {"fround", M_MATH_FROUND}, {"imul", M_MATH_IMUL},
    {"clz32", M_MATH_CLZ32}, {"f16round", M_MATH_F16ROUND},
    {"pow", M_MATH_POW}, {"max", M_MATH_MAX}, {"min", M_MATH_MIN},
    {"random", M_MATH_RANDOM}, {"sign", M_MATH_SIGN}, {"log", M_MATH_LOG},
    {"exp", M_MATH_EXP}, {"sin", M_MATH_SIN}, {"cos", M_MATH_COS},
    {"tan", M_MATH_TAN}, {NULL, 0},
};

static const MethodName json_methods[] = {
    {"stringify", M_JSON_STRINGIFY}, {"parse", M_JSON_PARSE},
    {"reader", M_JSTREAM_READER}, {"push", M_JSTREAM_PUSH},
    {"next", M_JSTREAM_NEXT}, {"end", M_JSTREAM_END},
    {"done", M_JSTREAM_DONE}, {"close", M_JSTREAM_CLOSE},
    {"position", M_JSTREAM_POSITION}, {"writer", M_JSTREAM_WRITER}, {NULL, 0},
};

static const MethodName object_methods[] = {
    {"keys", M_OBJ_KEYS}, {"values", M_OBJ_VALUES}, {"entries", M_OBJ_ENTRIES},
    {"hasOwn", M_OBJ_HASOWN}, {"assign", M_OBJ_ASSIGN},
    {"fromEntries", M_OBJ_FROM_ENTRIES}, {"groupBy", M_OBJ_GROUPBY},
    {"getOwnPropertyDescriptor", M_OBJ_GETOWNDESCRIPTOR},
    // Two names the compiler has answered since they landed and this table
    // never did, so a receiver whose type is only known at run time could not
    // reach them.
    {"getOwnPropertyNames", M_OBJ_GETOWNNAMES}, {"is", M_OBJ_IS},
    {"isFrozen", M_OBJ2_IS_FROZEN}, {"isSealed", M_OBJ2_IS_SEALED},
    {"isExtensible", M_OBJ2_IS_EXTENSIBLE},
    {"getOwnPropertyDescriptors", M_OBJ2_GET_OWN_DESCRIPTORS}, {NULL, 0},
};

// What the Array object itself carries. `from` and `of` were the same hole the
// six instance doors were: the compiler has had both since they landed, and a
// value typed as the Array object -- `const A: any = Array; A.from(xs)` -- was
// told "object has no method 'from'" for the want of these two rows.
static const MethodName array_static_methods[] = {
    {"isArray", M_ARR_ISARRAY}, {"from", M_ARR_FROM}, {"of", M_ARR_OF},
    {"fromAsync", M_ARR_FROM_ASYNC}, {NULL, 0},
};

static const MethodName env_methods[] = {
    {"get", M_ENV_GET}, {"has", M_ENV_HAS}, {"all", M_ENV_ALL}, {NULL, 0},
};

static const MethodName promise_methods[] = {
    {"all", M_PROMISE_ALL}, {"allSettled", M_PROMISE_ALL_SETTLED},
    {"race", M_PROMISE_RACE}, {"any", M_PROMISE_ANY},
    {"resolve", M_PROMISE_RESOLVE}, {"reject", M_PROMISE_REJECT},
    {"try", M_PROMISE_TRY}, {"withResolvers", M_PROMISE_WITH_RESOLVERS},
    {NULL, 0},
};

static const MethodName coro_methods[] = {
    {"next", M_CORO_NEXT}, {"send", M_CORO_SEND}, {"return", M_CORO_RETURN},
    {NULL, 0},
};

static const MethodName promise_instance_methods[] = {
    {"then", M_PROMISE_THEN}, {"catch", M_PROMISE_CATCH},
    {"finally", M_PROMISE_FINALLY}, {NULL, 0},
};

static const MethodName base64_methods[] = {
    {"encode", M_BASE64_ENCODE}, {"decode", M_BASE64_DECODE},
    {"encodeUrl", M_BASE64_ENCODE_URL}, {"decodeUrl", M_BASE64_DECODE_URL},
    {NULL, 0},
};

static const MethodName gzip_methods[] = {
    {"compress", M_GZIP_COMPRESS}, {"decompress", M_GZIP_DECOMPRESS}, {NULL, 0},
};

static const MethodName stream_methods[] = {
    {"reader", M_STREAM_READER}, {"writer", M_STREAM_WRITER},
    {"read", M_STREAM_READ}, {"write", M_STREAM_WRITE},
    {"flush", M_STREAM_FLUSH}, {"close", M_STREAM_CLOSE}, {NULL, 0},
};

static const MethodName image_methods[] = {
    {"decode", M_IMAGE_DECODE}, {"decodeFile", M_IMAGE_DECODE_FILE},
    {"format", M_IMAGE_FORMAT}, {"info", M_IMAGE_INFO}, {"size", M_IMAGE_SIZE},
    {"width", M_IMAGE_WIDTH}, {"height", M_IMAGE_HEIGHT}, {"create", M_IMAGE_CREATE},
    {"fromRGBA", M_IMAGE_FROM_RGBA}, {"toRGBA", M_IMAGE_TO_RGBA},
    {"getPixel", M_IMAGE_GET_PIXEL}, {"setPixel", M_IMAGE_SET_PIXEL},
    {"fill", M_IMAGE_FILL}, {"resize", M_IMAGE_RESIZE}, {"crop", M_IMAGE_CROP},
    {"encode", M_IMAGE_ENCODE}, {"save", M_IMAGE_SAVE},
    {NULL, 0},
};

static const MethodName canvas_methods[] = {
    {"new", M_CANVAS_NEW}, {"width", M_CANVAS_WIDTH}, {"height", M_CANVAS_HEIGHT},
    {"toImage", M_CANVAS_TO_IMAGE}, {"encode", M_CANVAS_ENCODE},
    {"getPixel", M_CANVAS_GET_PIXEL}, {"setPixel", M_CANVAS_SET_PIXEL},
    {"save", M_CANVAS_SAVE}, {"restore", M_CANVAS_RESTORE},
    {"translate", M_CANVAS_TRANSLATE}, {"scale", M_CANVAS_SCALE},
    {"rotate", M_CANVAS_ROTATE}, {"transform", M_CANVAS_TRANSFORM},
    {"setTransform", M_CANVAS_SET_TRANSFORM}, {"setFill", M_CANVAS_SET_FILL},
    {"setStroke", M_CANVAS_SET_STROKE}, {"linearGradient", M_CANVAS_LINEAR_GRADIENT},
    {"radialGradient", M_CANVAS_RADIAL_GRADIENT},
    {"setLineWidth", M_CANVAS_SET_LINE_WIDTH},
    {"setLineJoin", M_CANVAS_SET_LINE_JOIN}, {"setLineCap", M_CANVAS_SET_LINE_CAP},
    {"setMiterLimit", M_CANVAS_SET_MITER_LIMIT},
    {"setGlobalAlpha", M_CANVAS_SET_GLOBAL_ALPHA},
    {"beginPath", M_CANVAS_BEGIN_PATH}, {"moveTo", M_CANVAS_MOVE_TO},
    {"lineTo", M_CANVAS_LINE_TO}, {"quadTo", M_CANVAS_QUAD_TO},
    {"cubicTo", M_CANVAS_CUBIC_TO}, {"arc", M_CANVAS_ARC},
    {"ellipse", M_CANVAS_ELLIPSE}, {"closePath", M_CANVAS_CLOSE_PATH},
    {"rect", M_CANVAS_RECT}, {"roundRect", M_CANVAS_ROUND_RECT},
    {"fill", M_CANVAS_FILL}, {"stroke", M_CANVAS_STROKE}, {"clip", M_CANVAS_CLIP},
    {"fillRect", M_CANVAS_FILL_RECT}, {"strokeRect", M_CANVAS_STROKE_RECT},
    {"clearRect", M_CANVAS_CLEAR_RECT}, {"drawImage", M_CANVAS_DRAW_IMAGE},
    {"loadFont", M_CANVAS_LOAD_FONT}, {"fontInfo", M_CANVAS_FONT_INFO},
    {"fonts", M_CANVAS_FONTS}, {"setFont", M_CANVAS_SET_FONT},
    {"setTextAlign", M_CANVAS_SET_TEXT_ALIGN},
    {"setTextBaseline", M_CANVAS_SET_TEXT_BASELINE},
    {"measureText", M_CANVAS_MEASURE_TEXT}, {"fillText", M_CANVAS_FILL_TEXT},
    {"strokeText", M_CANVAS_STROKE_TEXT},
    {NULL, 0},
};

static const MethodName zlib_methods[] = {
    {"deflate", M_ZLIB_DEFLATE}, {"inflate", M_ZLIB_INFLATE},
    {"deflateRaw", M_ZLIB_DEFLATE_RAW}, {"inflateRaw", M_ZLIB_INFLATE_RAW},
    {"deflateSync", M_ZLIB2_DEFLATE_SYNC}, {"inflateSync", M_ZLIB2_INFLATE_SYNC},
    {"deflateRawSync", M_ZLIB2_DEFLATE_RAW_SYNC},
    {"inflateRawSync", M_ZLIB2_INFLATE_RAW_SYNC},
    {"gzipSync", M_ZLIB2_GZIP_SYNC}, {"gunzipSync", M_ZLIB2_GUNZIP_SYNC},
    {"crc32", M_ZLIB2_CRC32}, {"crc32c", M_ZLIB2_CRC32C},
    {NULL, 0},
};

static const MethodName process_methods[] = {
    {"exit", M_PROCESS_EXIT}, {"cwd", M_PROCESS_CWD},
    {"chdir", M_PROCESS_CHDIR}, {"kill", M_PROCESS_KILL},
    {"spawn", M_PROCESS_SPAWN}, {"wait", M_PROCESS_WAIT},
    {"exec", M_PROCESS_EXEC}, {"signalName", M_PROCESS_SIGNAL_NAME},
    {"signalNumber", M_PROCESS_SIGNAL_NUMBER}, {NULL, 0},
};

static const MethodName stdout_methods[] = {
    {"write", M_PROCESS_STDOUT_WRITE}, {NULL, 0},
};

static const MethodName stderr_methods[] = {
    {"write", M_PROCESS_STDERR_WRITE}, {NULL, 0},
};

static const MethodName crypto_methods[] = {
    {"md5", M_CRYPTO_MD5}, {"sha1", M_CRYPTO_SHA1}, {"sha256", M_CRYPTO_SHA256},
    {"sha512", M_CRYPTO_SHA512}, {"hash", M_CRYPTO_HASH}, {"hmac", M_CRYPTO_HMAC},
    {"pbkdf2", M_CRYPTO_PBKDF2}, {"randomBytes", M_CRYPTO_RANDOM_BYTES},
    {"randomHex", M_CRYPTO_RANDOM_HEX}, {"randomInt", M_CRYPTO_RANDOM_INT},
    {"uuid", M_CRYPTO_UUID}, {"aesEncrypt", M_CRYPTO_AES_ENCRYPT},
    {"aesDecrypt", M_CRYPTO_AES_DECRYPT}, {"equal", M_CRYPTO_EQUAL},
    {"randomUUID", M_CRYPTO2_RANDOM_UUID}, {"pbkdf2Sync", M_CRYPTO2_PBKDF2_SYNC},
    {"hkdfSync", M_CRYPTO2_HKDF_SYNC}, {"timingSafeEqual", M_CRYPTO2_TIMING_SAFE_EQUAL},
    {"getHashes", M_CRYPTO2_GET_HASHES}, {"getFips", M_CRYPTO2_GET_FIPS},
    {"setFips", M_CRYPTO2_SET_FIPS}, {NULL, 0},
};

static const MethodName tui_methods[] = {
    {"start", M_TUI_START}, {"stop", M_TUI_STOP}, {"attached", M_TUI_ATTACHED},
    {"size", M_TUI_SIZE}, {"resize", M_TUI_RESIZE}, {"clear", M_TUI_CLEAR},
    {"text", M_TUI_TEXT}, {"box", M_TUI_BOX}, {"cursor", M_TUI_CURSOR},
    {"present", M_TUI_PRESENT}, {"feed", M_TUI_FEED}, {"key", M_TUI_KEY},
    {"mouse", M_TUI_MOUSE}, {"restore", M_TUI_RESTORE}, {"input", M_TUI_INPUT}, {"inputKey", M_TUI_INPUT_KEY}, {"inputDraw", M_TUI_INPUT_DRAW}, {"inputSet", M_TUI_INPUT_SET},
    {NULL, 0},
};

static const MethodName log_methods[] = {
    {"debug", M_LOG_DEBUG}, {"info", M_LOG_INFO}, {"warn", M_LOG_WARN},
    {"error", M_LOG_ERROR}, {"setLevel", M_LOG_SET_LEVEL},
    {"level", M_LOG_GET_LEVEL}, {"setFormat", M_LOG_SET_FORMAT},
    {"setOutput", M_LOG_SET_OUTPUT}, {NULL, 0},
};

static const MethodName unicode_methods[] = {
    {"normalize", M_UNICODE_NORMALIZE}, {"lower", M_UNICODE_LOWER},
    {"upper", M_UNICODE_UPPER}, {"fold", M_UNICODE_FOLD},
    {"equalFold", M_UNICODE_EQUAL_FOLD}, {"width", M_UNICODE_WIDTH},
    {"truncate", M_UNICODE_TRUNCATE}, {NULL, 0},
};

static const MethodName sqlite_methods[] = {
    {"open", M_SQLITE_OPEN}, {"close", M_SQLITE_CLOSE}, {"exec", M_SQLITE_EXEC},
    {"prepare", M_SQLITE_PREPARE}, {"bind", M_SQLITE_BIND}, {"step", M_SQLITE_STEP},
    {"column", M_SQLITE_COLUMN}, {"columnType", M_SQLITE_COLUMN_TYPE},
    {"finalize", M_SQLITE_FINALIZE},
    {"lastInsertRowid", M_SQLITE_LAST_INSERT_ROWID},
    {"changes", M_SQLITE_CHANGES}, {"errmsg", M_SQLITE_ERRMSG},
    {"available", M_SQLITE_AVAILABLE}, {"version", M_SQLITE_VERSION},
    {"openWith", M_SQLITE_OPEN_WITH}, {"columnBlob", M_SQLITE_COLUMN_BLOB},
    {"columnCount", M_SQLITE_COLUMN_COUNT}, {"columnName", M_SQLITE_COLUMN_NAME},
    {"errorCode", M_SQLITE_ERROR_CODE}, {"errorName", M_SQLITE_ERROR_NAME},
    {"bindCount", M_SQLITE_BIND_COUNT},
    {"columnDeclType", M_SQLITE_COLUMN_DECLTYPE}, {"reset", M_SQLITE_RESET},
    {NULL, 0},
};

static const MethodName memory_methods[] = {
    {"alloc", M_MEM_ALLOC}, {"free", M_MEM_FREE}, {"read", M_MEM_READ},
    {"write", M_MEM_WRITE}, {"readString", M_MEM_READ_STRING},
    {"writeString", M_MEM_WRITE_STRING}, {"size", M_MEM_SIZE},
    {"collect", M_MEM_COLLECT}, {"liveBytes", M_MEM_LIVE}, {"stats", M_MEM_STATS},
    {NULL, 0},
};

static const MethodName dns_methods[] = {
    {"lookup", M_DNS_LOOKUP}, {"lookupAsync", M_DNS_LOOKUP_ASYNC},
    {"getServers", M_DNS_GET_SERVERS},
    {"getDefaultResultOrder", M_DNS_GET_RESULT_ORDER},
    {"setDefaultResultOrder", M_DNS_SET_RESULT_ORDER},
    {"lookupService", M_DNS_LOOKUP_SERVICE},
    {"reverse", M_DNS_REVERSE}, {"reverseAsync", M_DNS_REVERSE_ASYNC},
    {NULL, 0},
};

static const MethodName net_methods[] = {
    {"listen", M_NET_LISTEN}, {"accept", M_NET_ACCEPT},
    {"connect", M_NET_CONNECT}, {"send", M_NET_SEND}, {"recv", M_NET_RECV},
    {"close", M_NET_CLOSE}, {"localPort", M_NET_LOCAL_PORT},
    {"setTimeout", M_NET_SET_TIMEOUT}, {"udpBind", M_NET_UDP_BIND},
    {"udpConnect", M_NET_UDP_CONNECT}, {"udpSend", M_NET_UDP_SEND},
    {"udpRecv", M_NET_UDP_RECV}, {"resolve", M_NET_RESOLVE},
    {"shutdown", M_NET_SHUTDOWN}, {"peerAddress", M_NET_PEER_ADDRESS},
    {"localAddress", M_NET_LOCAL_ADDRESS}, {"setBroadcast", M_NET_SET_BROADCAST},
    {"resolveMx", M_NET_RESOLVE_MX}, {"resolveTxt", M_NET_RESOLVE_TXT},
    {"resolveSrv", M_NET_RESOLVE_SRV},
    {"isIP", M_NET_ISIP}, {"isIPv4", M_NET_ISIPV4},
    {"isIPv6", M_NET_ISIPV6}, {"sendBytes", M_NET_SEND_BYTES},
    {"recvBytes", M_NET_RECV_BYTES}, {"available", M_NET_AVAILABLE},
    {"isConnected", M_NET_IS_CONNECTED}, {"socketType", M_NET_SOCKET_TYPE},
    {"listenUnix", M_NET_LISTEN_UNIX},
    {"connectUnix", M_NET_CONNECT_UNIX},
    {"udpSendBytes", M_NET_UDP_SEND_BYTES},
    {"udpRecvBytes", M_NET_UDP_RECV_BYTES},
    {"noDelay", M_NET_NO_DELAY}, {"setNoDelay", M_NET_SET_NO_DELAY},
    {"keepAlive", M_NET_KEEP_ALIVE}, {"setKeepAlive", M_NET_SET_KEEP_ALIVE},
    {"ttl", M_NET_TTL}, {"setTtl", M_NET_SET_TTL},
    {"recvBuffer", M_NET_RECV_BUFFER}, {"sendBuffer", M_NET_SEND_BUFFER},
    {"setRecvBuffer", M_NET_SET_RECV_BUFFER},
    {"setSendBuffer", M_NET_SET_SEND_BUFFER}, {NULL, 0},
};

static const MethodName http_methods[] = {
    {"request", M_HTTP_REQUEST}, {"get", M_HTTP_GET}, {"post", M_HTTP_POST},
    {"listen", M_HTTP_LISTEN}, {"serve", M_HTTP_SERVE},
    {"serveOnce", M_HTTP_SERVE_ONCE}, {"urlEncode", M_HTTP_URL_ENCODE},
    {"isValidHeaderName", M_HTTP3_IS_VALID_HEADER_NAME},
    {"isValidHeaderValue", M_HTTP3_IS_VALID_HEADER_VALUE},
    {"urlDecode", M_HTTP_URL_DECODE}, {"put", M_HTTP_PUT},
    {"patch", M_HTTP_PATCH}, {"delete", M_HTTP_DELETE}, {"head", M_HTTP_HEAD},
    {"statusText", M_HTTP_STATUS_TEXT},
    {"validateHeaderName", M_HTTP_VALIDATE_HEADER_NAME},
    {"validateHeaderValue", M_HTTP_VALIDATE_HEADER_VALUE},
    {"dateHeader", M_HTTP_DATE_HEADER},
    {"parseDateHeader", M_HTTP_PARSE_DATE_HEADER},
    {"parseCookie", M_HTTP_PARSE_COOKIE}, {"header", M_HTTP_HEADER},
    {"parseSetCookie", M_HTTP_PARSE_SET_COOKIE},
    {"formatSetCookie", M_HTTP_FORMAT_SET_COOKIE}, {NULL, 0},
};

static const MethodName ws_methods[] = {
    {"connect", M_WS_CONNECT}, {"accept", M_WS_ACCEPT},
    {"acceptRequest", M_WS_ACCEPT_REQUEST}, {"send", M_WS_SEND},
    {"sendBinary", M_WS_SEND_BINARY}, {"recv", M_WS_RECV},
    {"ping", M_WS_PING}, {"close", M_WS_CLOSE}, {"isOpen", M_WS_IS_OPEN},
    {NULL, 0},
};

static const MethodName h2_methods[] = {
    {"connect", M_H2_CONNECT}, {"request", M_H2_REQUEST}, {"read", M_H2_READ},
    {"close", M_H2_CLOSE}, {NULL, 0},
};

static const MethodName fs_methods[] = {
    {"scanLoad", M_FS_SCAN_LOAD}, {"scanRelease", M_FS_SCAN_RELEASE},
    {"scanFilesAsync", M_FS_SCAN_FILES_ASYNC},
    {"readFile", M_FS_READ_FILE}, {"readFileSync", M_FS_READ_FILE},
    {"readFileBytes", M_FS_READ_FILE_BYTES},
    {"writeFile", M_FS_WRITE_FILE}, {"writeFileSync", M_FS_WRITE_FILE},
    {"appendFile", M_FS_APPEND_FILE}, {"appendFileSync", M_FS_APPEND_FILE},
    {"exists", M_FS_EXISTS}, {"existsSync", M_FS_EXISTS},
    {"stat", M_FS_STAT}, {"statSync", M_FS_STAT},
    {"lstat", M_FS_LSTAT}, {"lstatSync", M_FS_LSTAT},
    {"access", M_FS_ACCESS}, {"accessSync", M_FS_ACCESS},
    {"mkdir", M_FS_MKDIR}, {"mkdirSync", M_FS_MKDIR},
    {"mkdtemp", M_FS_MKDTEMP}, {"mkdtempSync", M_FS_MKDTEMP},
    {"mkstemp", M_FS_MKSTEMP}, {"mkstempSync", M_FS_MKSTEMP},
    {"fchmodSync", M_FS_FCHMOD}, {"futimesSync", M_FS_FUTIMES},
    {"lutimesSync", M_FS_LUTIMES},
    {"readdir", M_FS_READDIR}, {"readdirSync", M_FS_READDIR},
    {"rmdir", M_FS_RMDIR}, {"rmdirSync", M_FS_RMDIR},
    {"rm", M_FS_RM}, {"rmSync", M_FS_RM},
    {"unlink", M_FS_UNLINK}, {"unlinkSync", M_FS_UNLINK},
    {"rename", M_FS_RENAME}, {"renameSync", M_FS_RENAME},
    {"copyFile", M_FS_COPY_FILE}, {"copyFileSync", M_FS_COPY_FILE},
    {"cp", M_FS_CP}, {"cpSync", M_FS_CP},
    {"realpath", M_FS_REALPATH}, {"realpathSync", M_FS_REALPATH},
    {"readlink", M_FS_READLINK}, {"readlinkSync", M_FS_READLINK},
    {"symlink", M_FS_SYMLINK}, {"symlinkSync", M_FS_SYMLINK},
    {"link", M_FS_LINK}, {"linkSync", M_FS_LINK},
    {"chmod", M_FS_CHMOD}, {"chmodSync", M_FS_CHMOD},
    {"chown", M_FS_CHOWN}, {"chownSync", M_FS_CHOWN},
    {"lchown", M_FS_LCHOWN}, {"lchownSync", M_FS_LCHOWN},
    {"utimes", M_FS_UTIMES}, {"utimesSync", M_FS_UTIMES},
    {"lutimes", M_FS_LUTIMES},
    {"truncate", M_FS_TRUNCATE}, {"truncateSync", M_FS_TRUNCATE},
    {"open", M_FS_OPEN}, {"openSync", M_FS_OPEN},
    {"close", M_FS_CLOSE}, {"closeSync", M_FS_CLOSE},
    {"read", M_FS_READ}, {"readSync", M_FS_READ},
    {"readBytes", M_FS_READ_BYTES},
    {"write", M_FS_WRITE}, {"writeSync", M_FS_WRITE},
    {"fstat", M_FS_FSTAT}, {"fstatSync", M_FS_FSTAT},
    {"fsync", M_FS_FSYNC}, {"fsyncSync", M_FS_FSYNC},
    {"fdatasync", M_FS_FDATASYNC}, {"fdatasyncSync", M_FS_FDATASYNC},
    {"ftruncate", M_FS_FTRUNCATE}, {"ftruncateSync", M_FS_FTRUNCATE},
    {"fchmod", M_FS_FCHMOD}, {"fchown", M_FS_FCHOWN},
    {"futimes", M_FS_FUTIMES},
    {"lseek", M_FS_LSEEK}, {"lseekSync", M_FS_LSEEK},
    {"statfs", M_FS_STATFS}, {"statfsSync", M_FS_STATFS},
    {"readv", M_FS_READV}, {"readvSync", M_FS_READV},
    {"writev", M_FS_WRITEV}, {"writevSync", M_FS_WRITEV},
    {"glob", M_FS_GLOB}, {"globSync", M_FS_GLOB},
    {"constants", M_FS_CONSTANTS},
    {"watch", M_FS_WATCH}, {"watchRead", M_FS_WATCH_READ},
    {"watchClose", M_FS_WATCH_CLOSE},
    {"cwd", M_FS_CWD}, {"getcwd", M_FS_CWD}, {"chdir", M_FS_CHDIR},
    {"umask", M_FS_UMASK}, {"sync", M_FS_SYNC}, {"syncfs", M_FS_SYNCFS},
    {"fallocate", M_FS_FALLOCATE}, {"mkfifo", M_FS_MKFIFO},
    {"getxattr", M_FS_GETXATTR}, {"setxattr", M_FS_SETXATTR},
    {"listxattr", M_FS_LISTXATTR}, {"removexattr", M_FS_REMOVEXATTR},
    {"fgetxattr", M_FS_FGETXATTR}, {"fsetxattr", M_FS_FSETXATTR},
    {"flistxattr", M_FS_FLISTXATTR}, {"fremovexattr", M_FS_FREMOVEXATTR},
    {"opendir", M_FS_OPENDIR},
    {"readFileAsync", M_FS_READ_FILE_ASYNC},
    {"readFileBytesAsync", M_FS_READ_FILE_BYTES_ASYNC},
    {"writeFileAsync", M_FS_WRITE_FILE_ASYNC},
    {"appendFileAsync", M_FS_APPEND_FILE_ASYNC},
    {"statAsync", M_FS_STAT_ASYNC},
    {"lstatAsync", M_FS_LSTAT_ASYNC},
    {"readdirAsync", M_FS_READDIR_ASYNC},
    {"mkdirAsync", M_FS_MKDIR_ASYNC},
    {"mkdtempAsync", M_FS_MKDTEMP_ASYNC},
    {"unlinkAsync", M_FS_UNLINK_ASYNC},
    {"renameAsync", M_FS_RENAME_ASYNC},
    {"realpathAsync", M_FS_REALPATH_ASYNC},
    {"readlinkAsync", M_FS_READLINK_ASYNC},
    {"chmodAsync", M_FS_CHMOD_ASYNC},
    {"truncateAsync", M_FS_TRUNCATE_ASYNC},
    {"openAsync", M_FS_OPEN_ASYNC},
    {"closeAsync", M_FS_CLOSE_ASYNC},
    {"readAsync", M_FS_READ_ASYNC},
    {"readBytesAsync", M_FS_READ_BYTES_ASYNC},
    {"writeAsync", M_FS_WRITE_ASYNC},
    {"fstatAsync", M_FS_FSTAT_ASYNC},
    {"fsyncAsync", M_FS_FSYNC_ASYNC},
    {"ftruncateAsync", M_FS_FTRUNCATE_ASYNC},
    {"statfsAsync", M_FS_STATFS_ASYNC},
    {"rmAsync", M_FS_RM_ASYNC},
    {"accessAsync", M_FS_ACCESS_ASYNC},
    {"copyFileAsync", M_FS_COPY_FILE_ASYNC},
    {NULL, 0},
};

static const MethodName os_methods[] = {
    {"getpid", M_OS_GETPID}, {"getppid", M_OS_GETPPID},
    {"getpgrp", M_OS_GETPGRP}, {"getpgid", M_OS_GETPGID},
    {"setpgid", M_OS_SETPGID}, {"getsid", M_OS_GETSID},
    {"setsid", M_OS_SETSID}, {"getuid", M_OS_GETUID},
    {"geteuid", M_OS_GETEUID}, {"getgid", M_OS_GETGID},
    {"getegid", M_OS_GETEGID}, {"getgroups", M_OS_GETGROUPS},
    {"setuid", M_OS_SETUID}, {"seteuid", M_OS_SETEUID},
    {"setgid", M_OS_SETGID}, {"setegid", M_OS_SETEGID},
    {"setgroups", M_OS_SETGROUPS}, {"getlogin", M_OS_GETLOGIN},
    {"uname", M_OS_UNAME}, {"hostname", M_OS_HOSTNAME},
    {"sethostname", M_OS_SETHOSTNAME}, {"cwd", M_OS_CWD},
    {"getcwd", M_OS_CWD}, {"chdir", M_OS_CHDIR}, {"umask", M_OS_UMASK},
    {"nice", M_OS_NICE}, {"getpriority", M_OS_GETPRIORITY},
    {"getPriority", M_OS_GETPRIORITY}, {"setpriority", M_OS_SETPRIORITY},
    {"setPriority", M_OS_SETPRIORITY}, {"uptime", M_OS_UPTIME},
    {"loadavg", M_OS_LOADAVG}, {"totalmem", M_OS_TOTALMEM},
    {"freemem", M_OS_FREEMEM}, {"cpus", M_OS_CPUS},
    {"availableParallelism", M_OS_AVAILABLE_PARALLELISM},
    {"cpuUsage", M_OS_CPU_USAGE}, {"memoryUsage", M_OS_MEMORY_USAGE},
    {"resourceUsage", M_OS_RESOURCE_USAGE}, {"times", M_OS_TIMES},
    {"userInfo", M_OS_USER_INFO}, {"networkInterfaces", M_OS_NETWORK_INTERFACES},
    {"hrtime", M_OS_HRTIME}, {"hrtimeBigint", M_OS_HRTIME_BIGINT},
    {"endianness", M_OS_ENDIANNESS}, {"type", M_OS_TYPE},
    {"machine", M_OS_MACHINE}, {"kernelRelease", M_OS_KERNEL_RELEASE},
    {"kernelVersion", M_OS_KERNEL_VERSION}, {"sysconf", M_OS_SYSCONF},
    {"getrlimit", M_OS_GETRLIMIT}, {"setrlimit", M_OS_SETRLIMIT},
    {"getrusage", M_OS_GETRUSAGE}, {"exit", M_OS_EXIT},
    {"abort", M_OS_ABORT}, {"kill", M_OS_KILL}, {"raise", M_OS_RAISE},
    {"signal", M_OS_SIGNAL}, {"onSignal", M_OS_ON_SIGNAL},
    {"offSignal", M_OS_OFF_SIGNAL}, {"pendingSignals", M_OS_PENDING_SIGNALS},
    {"sigprocmask", M_OS_SIGPROCMASK}, {"alarm", M_OS_ALARM},
    {"pause", M_OS_PAUSE}, {"setExitCode", M_OS_SET_EXIT_CODE},
    {"getenv", M_OS_GETENV}, {"setenv", M_OS_SETENV},
    {"unsetenv", M_OS_UNSETENV}, {"clearenv", M_OS_CLEARENV},
    {"environ", M_OS_ENVIRON}, {"system", M_OS_SYSTEM},
    {"popen", M_OS_POPEN}, {"pclose", M_OS_PCLOSE},
    {"execSync", M_OS_EXEC_SYNC}, {"execFileSync", M_OS_EXEC_FILE_SYNC},
    {"spawnSync", M_OS_SPAWN_SYNC}, {"exec", M_OS_EXEC},
    {"execFile", M_OS_EXEC_FILE}, {"spawn", M_OS_SPAWN},
    {"spawnAttached", M_OS_SPAWN_ATTACHED}, {"fork", M_OS_FORK},
    {"execv", M_OS_EXECV}, {"execve", M_OS_EXECVE},
    {"execvp", M_OS_EXECVP}, {"execvpe", M_OS_EXECVPE},
    {"execl", M_OS_EXECL}, {"execlp", M_OS_EXECLP},
    {"wait", M_OS_WAIT}, {"waitpid", M_OS_WAITPID},
    {"pipe", M_OS_PIPE}, {"dup", M_OS_DUP}, {"dup2", M_OS_DUP2},
    {"close", M_OS_CLOSE}, {"decodeStatus", M_OS_DECODE_STATUS},
    {"setTitle", M_OS_SET_TITLE}, {"emitWarning", M_OS_EMIT_WARNING},
    {"nextTick", M_OS_NEXT_TICK}, {"onExit", M_OS_ON_EXIT},
    {"isatty", M_OS_ISATTY}, {"ttyname", M_OS_TTYNAME},
    {"getpwnam", M_OS_GETPWNAM}, {"getpwuid", M_OS_GETPWUID},
    {"getgrnam", M_OS_GETGRNAM}, {"getgrgid", M_OS_GETGRGID},
    {"constrainedMemory", M_OS_CONSTRAINED_MEMORY},
    {"availableMemory", M_OS_AVAILABLE_MEMORY},
    {"loadEnvFile", M_OS_LOAD_ENV_FILE}, {"homedir", M_OS_HOMEDIR},
    {"tmpdir", M_OS_TMPDIR},
    {NULL, 0},
};

static const MethodName path_methods[] = {
    {"join", M_PATH_JOIN}, {"resolve", M_PATH_RESOLVE},
    {"basename", M_PATH_BASENAME}, {"dirname", M_PATH_DIRNAME},
    {"extname", M_PATH_EXTNAME}, {"normalize", M_PATH_NORMALIZE},
    {"relative", M_PATH_RELATIVE}, {"isAbsolute", M_PATH_ISABSOLUTE},
    {"sep", M_PATH_SEP}, {"delimiter", M_PATH_DELIMITER}, {NULL, 0},
};

static const MethodName dyn_methods[] = {
    {"open", M_DYN_OPEN}, {"sym", M_DYN_SYM}, {"value", M_DYN_VALUE},
    {"libs", M_DYN_LIBS}, {NULL, 0},
};

static const MethodName url_methods[] = {
    {"parse", M_URL_PARSE}, {"format", M_URL_FORMAT},
    {"encode", M_URL_ENCODE}, {"decode", M_URL_DECODE},
    {"encodeComponent", M_URL_ENCODE_COMPONENT},
    {"decodeComponent", M_URL_DECODE_COMPONENT},
    {"searchParams", M_URL_SEARCH_PARAMS},
    {"pathToFileURL", M_URL2_PATH_TO_FILE_URL},
    {"fileURLToPath", M_URL2_FILE_URL_TO_PATH}, {NULL, 0},
};

// The members a function value carries. They are looked up by the tag of the
// receiver rather than by a namespace, because in the reference they belong to
// every callable, so `f.call`, `Math.max.apply` and a method used as a value
// all answer one of these three.
static const MethodName fn_methods[] = {
    {"call", M_FN_CALL}, {"apply", M_FN_APPLY}, {"bind", M_FN_BIND},
    {NULL, 0},
};

static const MethodName regex_methods[] = {
    {"test", M_REGEX_TEST}, {"exec", M_REGEX_EXEC}, {"match", M_REGEX_MATCH},
    {"matchAll", M_REGEX_MATCH_ALL}, {"replace", M_REGEX_REPLACE},
    {"split", M_REGEX_SPLIT}, {"toString", M_REGEX_TOSTRING}, {NULL, 0},
};

static int lookup(const MethodName *table, const char *name) {
    for (const MethodName *m = table; m->name; m++) {
        if (strcmp(m->name, name) == 0) return m->id;
    }
    return 0;
}

int tandem_method_id(Value recv, const char *name) {
    if (is_sstr(recv)) return lookup(str_methods, name);
    if (is_ptr(recv)) {
        switch (((Obj *)to_ptr(recv))->tag) {
            case T_STR: return lookup(str_methods, name);
            case T_ARR: return lookup(arr_methods, name);
            case T_CORO: return lookup(coro_methods, name);
            case T_PROMISE: return lookup(promise_instance_methods, name);
            case T_REGEX: return lookup(regex_methods, name);
            case T_FN:
            case T_BOUND:
            case T_MBOUND:
            case T_PARTIAL: return lookup(fn_methods, name);
            default: return 0;
        }
    }
    if (is_num(recv)) return lookup(num_methods, name);
    if (recv == V_TRUE || recv == V_FALSE) return lookup(bool_methods, name);
    if (recv == HOST_MATH) return lookup(math_methods, name);
    if (recv == HOST_JSON) return lookup(json_methods, name);
    if (recv == HOST_PROMISE) return lookup(promise_methods, name);
    if (recv == HOST_BASE64) return lookup(base64_methods, name);
    if (recv == HOST_GZIP) return lookup(gzip_methods, name);
    if (recv == HOST_STREAM) return lookup(stream_methods, name);
    if (recv == HOST_IMAGE) return lookup(image_methods, name);
    if (recv == HOST_CANVAS) return lookup(canvas_methods, name);
    if (recv == HOST_ZLIB) return lookup(zlib_methods, name);
    if (recv == HOST_CRYPTO) return lookup(crypto_methods, name);
    if (recv == HOST_LOG) return lookup(log_methods, name);
    if (recv == HOST_TUI) return lookup(tui_methods, name);
    if (recv == HOST_UNICODE) return lookup(unicode_methods, name);
    if (recv == HOST_SQLITE) return lookup(sqlite_methods, name);
    if (recv == HOST_MEMORY) return lookup(memory_methods, name);
    if (recv == HOST_NET) return lookup(net_methods, name);
    if (recv == HOST_DNS) return lookup(dns_methods, name);
    if (recv == HOST_HTTP) return lookup(http_methods, name);
    if (recv == HOST_WS) return lookup(ws_methods, name);
    if (recv == HOST_H2) return lookup(h2_methods, name);
    if (recv == HOST_FS) return lookup(fs_methods, name);
    if (recv == HOST_PATH) return lookup(path_methods, name);
    if (recv == HOST_DYN) return lookup(dyn_methods, name);
    if (recv == HOST_URL) return lookup(url_methods, name);
    if (recv == HOST_OS) return lookup(os_methods, name);
    if (recv == HOST_PROCESS) return lookup(process_methods, name);
    if (recv == HOST_STDOUT) return lookup(stdout_methods, name);
    if (recv == HOST_STDERR) return lookup(stderr_methods, name);
    if (recv == HOST_OBJECT) return lookup(object_methods, name);
    if (recv == HOST_ARRAY) return lookup(array_static_methods, name);
    if (recv == HOST_ENV) return lookup(env_methods, name);
    return 0;
}

// The constants Math carries beside its functions. The names are the ones
// runtime/builtins.c registers for the compiler, so a read through `any` sees
// the same values a typed read puts in the program.
static bool math_constant(const char *name, double *out) {
    if (strcmp(name, "PI") == 0) *out = 3.14159265358979323846;
    else if (strcmp(name, "E") == 0) *out = 2.71828182845904523536;
    else if (strcmp(name, "LN2") == 0) *out = 0.69314718055994530942;
    else if (strcmp(name, "SQRT2") == 0) *out = 1.41421356237309504880;
    else if (strcmp(name, "LN10") == 0) *out = 2.30258509299404568402;
    else if (strcmp(name, "LOG2E") == 0) *out = 1.44269504088896340736;
    else if (strcmp(name, "LOG10E") == 0) *out = 0.43429448190325182765;
    else if (strcmp(name, "SQRT1_2") == 0) *out = 0.70710678118654752440;
    else return false;
    return true;
}

// Function#name: the name a function was declared under. A closure has no room
// for a string, and every emitted function has exactly one name, so this is a
// table keyed by the code pointer, filled once per function by the compiler
// right after the closure is created.
typedef struct {
    void *code;
    const char *name;
} FnName;

static FnName *fn_names;
static size_t nfn_names, cap_fn_names;

void tandem_closure_set_name(Value fn, const char *name) {
    if (!name || !is_ptr(fn)) return;
    Fn *f = (Fn *)to_ptr(fn);
    if (f->h.tag != T_FN) return;
    for (size_t i = 0; i < nfn_names; i++)
        if (fn_names[i].code == f->code) return;
    if (nfn_names == cap_fn_names) {
        size_t cap = cap_fn_names ? cap_fn_names * 2 : 64;
        FnName *grown = (FnName *)realloc(fn_names, cap * sizeof *grown);
        if (!grown) return;
        fn_names = grown;
        cap_fn_names = cap;
    }
    fn_names[nfn_names].code = f->code;
    fn_names[nfn_names].name = name;
    nfn_names++;
}

static const char *fn_name_of(Value fn, bool *found) {
    *found = false;
    if (!is_ptr(fn)) return "";
    Obj *o = (Obj *)to_ptr(fn);
    if (o->tag == T_MBOUND) return fn_name_of(as_mbound(fn)->fn, found);
    if (o->tag != T_FN) return "";
    Fn *f = (Fn *)o;
    if (f->flags & FN_BUILTIN) return "";
    for (size_t i = 0; i < nfn_names; i++) {
        if (fn_names[i].code == f->code) {
            *found = true;
            return fn_names[i].name;
        }
    }
    *found = true; // a closure nobody named: the reference answers ""
    return "";
}

// Function#length for a callable that carries one: a closure's own count, a
// bound method's method, and a partial's inner function minus what it bound.
// A builtin's is not recorded here, and a number guessed for it would be a
// wrong answer rather than a missing name.
static bool callable_length(Value fn, double *out) {
    if (!is_ptr(fn)) return false;
    Obj *o = (Obj *)to_ptr(fn);
    if (o->tag == T_FN) {
        Fn *f = (Fn *)o;
        if (f->flags & FN_BUILTIN) return false;
        *out = (double)f->pad;
        return true;
    }
    if (o->tag == T_MBOUND) return callable_length(as_mbound(fn)->fn, out);
    if (o->tag == T_PARTIAL) {
        Partial *p = as_partial(fn);
        if (!callable_length(p->fn, out)) return false;
        *out -= (double)p->nfixed;
        if (*out < 0) *out = 0;
        return true;
    }
    return false;
}

Value tandem_member_get(Value obj, const char *name, int line, int col) {
    if (obj == V_NULL || obj == V_UNDEF) {
        char buf[160];
        snprintf(buf, sizeof buf, "Cannot read '%s' of %s", name,
                 obj == V_NULL ? "null" : "undefined");
        fail_here(buf, line, col);
    }
    if (is_inst(obj) || is_class(obj)) return tandem_obj_get(obj, name, line, col);
    if (is_objmap(obj)) {
        if (!tandem_objmap_has(obj, name)) {
            Value own = tandem_own_method(obj, name);
            if (own != V_UNDEF) return own;
        }
        return tandem_objmap_get(obj, name, line, col);
    }
#ifndef TANDEM_ALLOC_TIER
    if (obj == HOST_TERMINAL) return tandem_terminal_prop(name, line, col);
    if (obj == HOST_FS) return tandem_fs_prop(name);
    if (obj == HOST_OS) return tandem_os_prop(name);
    if (obj == HOST_PATH) {
        // The two constants, as properties rather than calls: JS composes
        // paths with path.sep and splits search paths with path.delimiter.
        if (strcmp(name, "sep") == 0) return tandem_str_new("/", 1);
        if (strcmp(name, "delimiter") == 0) return tandem_str_new(":", 1);
    }
    if (obj == HOST_PROCESS) return tandem_process_prop(name);
    if (obj == HOST_STDOUT || obj == HOST_STDERR)
        return tandem_process_stream_prop(obj, name);
#endif
    if (obj == HOST_MATH) {
        double c;
        if (math_constant(name, &c)) return from_double(c);
    }
    if (is_sstr(obj) && strcmp(name, "length") == 0)
        return from_double(tandem_str_cp_length(obj));
    if (is_ptr(obj)) {
        Obj *o = (Obj *)to_ptr(obj);
        // A loaded library answers the four things a program asks about it. The
        // handle is otherwise opaque: there is no unload to expose.
        if (o->tag == T_LIB) {
            DynLib *lib = (DynLib *)o;
            if (strcmp(name, "name") == 0) return lib->name;
            if (strcmp(name, "path") == 0) return lib->path;
            if (strcmp(name, "version") == 0) return lib->version;
            if (strcmp(name, "exports") == 0) return lib->exports;
            if (strcmp(name, "abi") == 0) return from_double((double)lib->abi);
        }
        // The same answer the typed path gives: the number of code points, not
        // of bytes. A member read on a dynamic value used to report the byte
        // count, so "héllo".length was 5 when the compiler knew the type and 6
        // when it did not, which is two answers to one question.
        if (o->tag == T_STR && strcmp(name, "length") == 0)
            return from_double(tandem_str_cp_len((Str *)o));
        if (o->tag == T_ARR && strcmp(name, "length") == 0)
            return from_double((double)((Arr *)o)->len);
        if ((o->tag == T_FN || o->tag == T_MBOUND) && strcmp(name, "name") == 0) {
            bool found = false;
            const char *text = fn_name_of(obj, &found);
            if (!found)
                tandem_panic("Type error: a builtin's name is not recorded", line, col);
            return tandem_str_new(text, strlen(text));
        }
        if (o->tag == T_PARTIAL && strcmp(name, "name") == 0) {
            // `f.bind(x)` answers "bound f", as the reference does.
            bool found = false;
            const char *text = fn_name_of(as_partial(obj)->fn, &found);
            if (!found)
                tandem_panic("Type error: a builtin's name is not recorded", line, col);
            char buf[192];
            snprintf(buf, sizeof buf, "bound %s", text);
            return tandem_str_new(buf, strlen(buf));
        }
        if ((o->tag == T_FN || o->tag == T_MBOUND || o->tag == T_PARTIAL) &&
            strcmp(name, "length") == 0) {
            double n;
            if (callable_length(obj, &n)) return from_double(n);
            tandem_panic("Type error: a builtin's length is not recorded", line, col);
        }
        if (o->tag == T_CORO && strcmp(name, "done") == 0)
            return tandem_coro_done(obj) ? V_TRUE : V_FALSE;
        if (o->tag == T_RESULT) {
            if (strcmp(name, "value") == 0) return ((Result *)o)->value;
            if (strcmp(name, "done") == 0)
                return ((Result *)o)->done ? V_TRUE : V_FALSE;
        }
        if (o->tag == T_REGEX) {
            Regex *r = (Regex *)o;
            if (strcmp(name, "source") == 0) return r->source;
            if (strcmp(name, "flags") == 0) return r->flags;
            if (strcmp(name, "lastIndex") == 0)
                return from_double((double)r->lastIndex);
            if (strcmp(name, "global") == 0) return r->global ? V_TRUE : V_FALSE;
            if (strcmp(name, "ignoreCase") == 0)
                return r->ignore_case ? V_TRUE : V_FALSE;
            if (strcmp(name, "multiline") == 0)
                return r->multiline ? V_TRUE : V_FALSE;
            if (strcmp(name, "dotAll") == 0) return r->dotall ? V_TRUE : V_FALSE;
            if (strcmp(name, "sticky") == 0) return r->sticky ? V_TRUE : V_FALSE;
            if (strcmp(name, "unicode") == 0) return r->unicode ? V_TRUE : V_FALSE;
            if (strcmp(name, "hasIndices") == 0)
                return r->has_indices ? V_TRUE : V_FALSE;
            if (strcmp(name, "unicodeSets") == 0)
                return r->unicode_sets ? V_TRUE : V_FALSE;
        }
    }
    Value own = tandem_own_method(obj, name);
    if (own != V_UNDEF) return own;
    int id = tandem_method_id(obj, name);
    if (id) return tandem_bound_new(obj, (uint32_t)id);
#ifndef TANDEM_ALLOC_TIER
    if (obj == HOST_ENV) {
        // env.NAME: the environment is a dynamic map.
        const char *v = tandem_env_value(name);
        return v ? tandem_str_new(v, strlen(v)) : V_UNDEF;
    }
#endif
    tandem_panic_value("Type error: cannot read property of ", obj, "", line, col);
    return V_UNDEF;
}

// A member read that tolerates absence: optional interface members and
// nullish bases read as undefined instead of failing.
Value tandem_member_get_optional(Value obj, const char *name, int line, int col) {
    if (obj == V_NULL || obj == V_UNDEF) return V_UNDEF;
    if (is_inst(obj) || is_class(obj))
        return tandem_obj_get_optional(obj, name, line, col);
    if (is_objmap(obj)) return tandem_objmap_get(obj, name, line, col);
    return tandem_member_get(obj, name, line, col);
}

void tandem_member_set(Value obj, const char *name, Value v, int line, int col) {
    if (obj == V_NULL || obj == V_UNDEF) {
        char buf[160];
        snprintf(buf, sizeof buf, "Cannot set '%s' of %s", name,
                 obj == V_NULL ? "null" : "undefined");
        fail_here(buf, line, col);
    }
    if (is_inst(obj) || is_class(obj)) {
        tandem_obj_set(obj, name, v, line, col);
        return;
    }
    if (is_objmap(obj)) {
        tandem_objmap_set(obj, name, v);
        return;
    }
#ifndef TANDEM_ALLOC_TIER
    if (obj == HOST_OS) {
        tandem_os_set_prop(name, v, line, col);
        return;
    }
#endif
    if (is_ptr(obj) && ((Obj *)to_ptr(obj))->tag == T_REGEX &&
        strcmp(name, "lastIndex") == 0) {
        Regex *r = (Regex *)to_ptr(obj);
        double d = tandem_to_number(v, "lastIndex", line, col);
        r->lastIndex = d < 0 ? 0 : (int)d;
        return;
    }
    char buf[200];
    snprintf(buf, sizeof buf, "Type error: cannot set property '%s' on %s", name,
             tandem_value_type_name(obj));
    fail_here(buf, line, col);
    (void)v;
}

// The one answer to "can this be walked": for-of, spread and Array.from all ask
// it, so they cannot disagree about what an iterable is. A Map and a Set are
// walked through the array their iteration makes, so they answer here without
// being arrays themselves.
bool tandem_is_iterable(Value v) {
    return is_arr(v) || is_str(v) || is_coro(v) || tandem_iter_is_value(v) ||
           tandem_map_iter_source(v) != V_UNDEF || tandem_obj_declares_iterate(v);
}

// Is this value an iterator the runtime made? `values()` hands one to a
// program, and that value is walked by the same answer everything else uses --
// there is no protocol of its own and no Symbol to key one with, so an iterator
// is iterable here because `tandem_is_iterable` says so.
bool tandem_iter_is_value(Value v) {
    return is_ptr(v) && ((Obj *)to_ptr(v))->tag == T_ITER;
}

Value tandem_iter_begin(Value v, int line, int col) {
    Value map_src = tandem_map_iter_source(v);
    if (map_src != V_UNDEF) return tandem_iter_begin(map_src, line, col);
    // An iterator walks itself, the way a reference iterator answers its own
    // Symbol.iterator with itself: re-wrapping one would restart it.
    if (tandem_iter_is_value(v)) return v;
    // A class declares itself walkable with a member called `iterate`, which is
    // the whole protocol: there is no Symbol to key one with, so the name is
    // the contract and the answer is walked by this same call.
    if (tandem_obj_declares_iterate(v)) {
        const char *cls = str_view(as_class(as_inst(v)->klass)->name)->data;
        Value src = tandem_obj_iterate(v, line, col);
        char buf[256];
        if (src == v) {
            snprintf(buf, sizeof buf,
                     "Type error: %s.iterate() answered its own receiver", cls);
            tandem_panic(buf, line, col);
            return V_UNDEF;
        }
        if (!tandem_is_iterable(src)) {
            snprintf(buf, sizeof buf,
                     "Type error: %s.iterate() answered %s, which cannot be walked",
                     cls, tandem_value_type_name(src));
            tandem_panic(buf, line, col);
            return V_UNDEF;
        }
        return tandem_iter_begin(src, line, col);
    }
    if (!tandem_is_iterable(v)) {
        // An instance names the member that would make it walkable rather than
        // only the type it is: the answer a program's author needs.
        if (is_inst(v)) {
            char buf[256];
            snprintf(buf, sizeof buf,
                     "Type error: %s is not iterable -- define iterate() on the class to walk it",
                     str_view(as_class(as_inst(v)->klass)->name)->data);
            tandem_panic(buf, line, col);
            return V_UNDEF;
        }
        tandem_panic_value("Type error: ", v, " is not iterable", line, col);
        return V_UNDEF;
    }
    int kind = is_str(v) ? 1 : is_coro(v) ? 2 : 0;
    Iter *it = (Iter *)tandem_alloc(sizeof(Iter));
    it->h.tag = T_ITER;
    it->h.size = sizeof(Iter);
    it->kind = kind;
    it->done = 0;
    it->index = 0;
    it->src = v;
    return ptr_value(it);
}

// An iterator over an array's own walk. `kind` 0 is the values `for..of` walks,
// 3 is the keys and 4 the entries, so the three array methods share one step
// rather than three implementations of one.
Value tandem_iter_over_array(Value arr, int32_t kind) {
    Iter *it = (Iter *)tandem_alloc(sizeof(Iter));
    it->h.tag = T_ITER;
    it->h.size = sizeof(Iter);
    it->kind = kind;
    it->done = 0;
    it->index = 0;
    it->src = arr;
    it->value = V_UNDEF;
    return ptr_value(it);
}

Value tandem_iter_step(Value iter) {
    Iter *it = as_iter(iter);
    switch (it->kind) {
        case 0: {
            Arr *a = as_arr(it->src);
            if (it->index >= (double)a->len) {
                it->done = 1;
                return V_UNDEF;
            }
            return a->data[(size_t)(it->index++)];
        }
        case 1: {
            Str *s = str_view(it->src);
            size_t i = (size_t)it->index;
            if (i >= s->len) {
                it->done = 1;
                return V_UNDEF;
            }
            size_t n = utf8_len_at(s->data, s->len, i);
            it->index += (double)n;
            unsigned char ch = (unsigned char)s->data[i];
            if (n == 1 && ch < 128) return ascii_char(ch);
            return tandem_str_new(s->data + i, n);
        }
        case 3: {
            // A key is the index itself: the array's own fields are its
            // elements, so the walk is the same one and only the answer moves.
            Arr *a = as_arr(it->src);
            if (it->index >= (double)a->len) {
                it->done = 1;
                return V_UNDEF;
            }
            return from_double(it->index++);
        }
        case 4: {
            Arr *a = as_arr(it->src);
            if (it->index >= (double)a->len) {
                it->done = 1;
                return V_UNDEF;
            }
            Value pair = tandem_array_new(2);
            tandem_array_push(pair, from_double(it->index));
            tandem_array_push(pair, a->data[(size_t)it->index]);
            it->index += 1;
            return pair;
        }
        case 2: {
            // Stepping a coroutine used to allocate a Result object per
            // iteration; the raw resume reports the outcome in place instead.
            Value v;
            if (tandem_coro_resume_raw(it->src, V_UNDEF, &v)) {
                it->done = 1;
                it->value = V_UNDEF;
                return V_UNDEF;
            }
            it->value = v;
            return v;
        }
        default:
            it->done = 1;
            return V_UNDEF;
    }
}

bool tandem_iter_done(Value iter) {
    return as_iter(iter)->done != 0;
}

// The `{ value, done }` a `.next()` call answers, built on the same step the
// loop uses, so the two cannot disagree about where an iterator is. An
// exhausted iterator keeps answering `{ value: undefined, done: true }`, as the
// reference's does, rather than failing or rewinding.
Value tandem_iter_slot(Value iter) {
    Iter *it = as_iter(iter);
    if (it->done) return V_UNDEF;
    return tandem_iter_step(iter);
}

Value tandem_iter_result_next(Value iter) {
    Iter *it = as_iter(iter);
    Value v = it->done ? V_UNDEF : tandem_iter_step(iter);
    Value out = tandem_objmap_new();
    tandem_objmap_set(out, "value", it->done ? V_UNDEF : v);
    tandem_objmap_set(out, "done", it->done ? V_TRUE : V_FALSE);
    return out;
}

Value tandem_spread(Value v, int line, int col) {
    Value iter = tandem_iter_begin(v, line, col);
    Value out = tandem_array_new(8);
    while (!tandem_iter_done(iter)) {
        Value item = tandem_iter_step(iter);
        if (tandem_iter_done(iter)) break;
        tandem_array_push(out, item);
    }
    return out;
}

// ---- calls --------------------------------------------------------------

Value tandem_partial_new(Value fn, Value *fixed, uint32_t nfixed) {
    size_t size = sizeof(Partial) + (size_t)nfixed * sizeof(Value);
    Partial *p = (Partial *)tandem_alloc(size);
    p->h.tag = T_PARTIAL;
    p->h.size = (uint32_t)size;
    p->fn = fn;
    p->nfixed = nfixed;
    p->pad = 0;
    for (uint32_t i = 0; i < nfixed; i++) p->fixed[i] = fixed[i];
    return ptr_value(p);
}

// `f.call` and `f.apply` on any callable value. The receiver of a function is
// not readable from inside it in this language -- there is no `this` outside a
// method -- so the thisArg the reference would install names something no
// program here can observe, and the call is the call. A method used as a value
// already carries the receiver it was taken from, so the same rule holds there
// for the same reason: `.call` cannot replace a receiver this language binds at
// extraction.
Value tandem_fn_method(uint32_t method, Value recv, int argc, Value *argv, int line,
                       int col) {
    if (method == M_FN_CALL) {
        if (argc < 1) return tandem_call(recv, 0, argv, line, col);
        return tandem_call(recv, argc - 1, argv + 1, line, col);
    }
    if (method == M_FN_BIND) {
        // `f.bind(receiver, a, b)` answers a function that runs a and b ahead of
        // whatever it is later called with. The receiver is not stored, for the
        // reason call and apply give: no body here can read one.
        uint32_t nfixed = argc >= 1 ? (uint32_t)(argc - 1) : 0;
        return tandem_partial_new(recv, nfixed ? argv + 1 : argv, nfixed);
    }
    if (method == M_FN_APPLY) {
        // The second argument is the whole argument list, so an absent or
        // nullish one is a call with no arguments, as it is in the reference.
        Value list = argc >= 2 ? argv[1] : V_UNDEF;
        if (list == V_UNDEF || list == V_NULL) return tandem_call(recv, 0, argv, line, col);
        if (!is_arr(list))
            fail_here("Type error: apply expects an array of arguments", line, col);
        return tandem_call(recv, (int)as_arr(list)->len, as_arr(list)->data, line, col);
    }
    fail_here("Type error: unknown method", line, col);
    return V_UNDEF;
}

Value tandem_method_call(uint32_t method, Value recv, int argc, Value *argv,
                         int line, int col) {
    // A method declared to take any number of arguments cannot be served by the
    // six slots below, so a longer call goes to the argv form first.
    // A string method declared to take any number of arguments goes first too,
    // for the same reason the array family does.
    if (argc > 6 && method_is_str(method)) {
        Value got = tandem_str_method_many(method, recv, argc, argv);
        if (got != V_UNDEF) return got;
    }
    if (argc > 6 && method_is_arr(method)) {
        Value got = tandem_arr_method_many(method, recv, argc, argv);
        if (got != V_UNDEF) return got;
    }
    // call and apply forward the whole argument list, which the six slots below
    // cannot hold, so they are answered from argv before the truncation.
    // The three Math functions declared to take any number of arguments cannot
    // be served by the six slots either, for the same reason.
    if (argc > 6 && method_is_host(method)) {
        Value got = tandem_host_method_many(method, recv, argc, argv);
        if (got != V_UNDEF) return got;
    }
#ifndef TANDEM_ALLOC_TIER
    // The path block carries no family, so a wide call to it would fall through
    // to "unknown method" below: answer it from argv first.
    if (argc > 6 && (method == M_PATH_JOIN || method == M_PATH_RESOLVE)) {
        Value got = tandem_path_method_many(method, argc, argv);
        if (got != V_UNDEF) return got;
    }
#endif
    if (method_is_fn(method)) return tandem_fn_method(method, recv, argc, argv, line, col);
    Value a[6];
    for (int i = 0; i < 6; i++) a[i] = i < argc ? argv[i] : V_UNDEF;
    // The two functions `Promise.withResolvers` hands out are this: a promise
    // carried as the receiver, and an id that settles it. They are not methods
    // of any family, so they are answered before the family dispatch below.
    if (method == M_PROMISE_CAP_RESOLVE) {
        tandem_promise_resolve(recv, a[0]);
        return V_UNDEF;
    }
    if (method == M_PROMISE_CAP_REJECT) {
        tandem_promise_reject(recv, a[0]);
        return V_UNDEF;
    }
    if (method_is_str(method))
        return tandem_str_method(method, recv, argc, a[0], a[1], a[2], a[3], a[4],
                                 a[5]);
    if (method_is_arr(method))
        return tandem_arr_method(method, recv, argc, a[0], a[1], a[2], a[3], a[4],
                                 a[5]);
    if (method_is_host(method))
        return tandem_host_method(method, recv, argc, a[0], a[1], a[2], a[3], a[4],
                                  a[5]);
    if (method_is_regex(method))
        return tandem_regex_method(method, recv, argc, a[0], a[1], a[2], a[3],
                                   a[4], a[5]);
    if (method_is_coro(method))
        return tandem_coro_method(method, recv, argc, a[0], a[1], a[2], a[3], a[4],
                                  a[5]);
    if (method_is_num(method))
        return tandem_num_method(method, recv, argc, a[0], a[1], a[2], a[3], a[4],
                                 a[5]);
    if (method_is_bool(method))
        return tandem_bool_method(method, recv, argc, a[0], a[1], a[2], a[3], a[4],
                                  a[5]);
    if (method_is_promise(method)) {
        if (method == M_PROMISE_FINALLY) return tandem_promise_finally(recv, a[0]);
        return tandem_promise_then(recv, a[0], method == M_PROMISE_CATCH);
    }
    fail_here("Type error: unknown method", line, col);
    return V_UNDEF;
}

Value tandem_bound_call(Value self, int argc, Value a0, Value a1, Value a2,
                        Value a3, Value a4, Value a5) {
    Bound *b = as_bound(self);
    Value argv[6] = {a0, a1, a2, a3, a4, a5};
    return tandem_method_call(b->method, b->recv, argc, argv, 0, 0);
}

Value tandem_call(Value fn, int argc, Value *argv, int line, int col) {
    if (is_ptr(fn)) {
        uint32_t tag = ((Obj *)to_ptr(fn))->tag;
        if (tag == T_FN || tag == T_BOUND || tag == T_MBOUND || tag == T_PARTIAL)
            return tandem_invoke(fn, fn, argc, argv, line, col);
    }
    tandem_panic_value("Type error: ", fn, " is not a function", line, col);
    return V_UNDEF;
}

// ---- builtin function values -------------------------------------------

#define BUILTIN_CACHE 64

static Value builtin_cache[BUILTIN_CACHE];

static Value tandem_b_readbyte(Value self, int argc, Value a0, Value a1,
                              Value a2, Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a0; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    unsigned char c = 0;
    ssize_t n = read(0, &c, 1);
    return from_double(n == 1 ? (double)c : -1.0);
}

static Value tandem_b_writebyte(Value self, int argc, Value a0, Value a1,
                               Value a2, Value a3, Value a4, Value a5) {
    (void)self; (void)argc; (void)a1; (void)a2; (void)a3; (void)a4; (void)a5;
    unsigned char c = (unsigned char)tandem_to_number(a0, "writeByte", 0, 0);
    ssize_t n = write(1, &c, 1);
    return from_double(n == 1 ? 1.0 : -1.0);
}

Value tandem_builtin(int id) {
    if (id <= 0 || id >= BUILTIN_CACHE) return V_UNDEF;
    if (builtin_cache[id] != 0) return builtin_cache[id];
    void *code = NULL;
    uint32_t min_args = 0, max_args = 6, flags = FN_BUILTIN;
    switch (id) {
#ifndef TANDEM_ALLOC_TIER
        case B_PRINT:
            code = (void *)tandem_b_print_mem;
            flags = FN_BUILTIN | FN_MEM;
            break;
#endif
        case B_PARSEINT:
            code = (void *)tandem_b_parseint;
            min_args = 1;
            max_args = 2;
            break;
        case B_PARSEFLOAT:
            code = (void *)tandem_b_parsefloat;
            min_args = 1;
            max_args = 1;
            break;
        case B_FROMCHARCODE:
            code = (void *)tandem_b_fromcharcode_mem;
            flags = FN_BUILTIN | FN_MEM;
            break;
        case B_FROMCODEPOINT:
            code = (void *)tandem_b_fromcodepoint_mem;
            flags = FN_BUILTIN | FN_MEM;
            break;
        case B_ISINTEGER:
            code = (void *)tandem_b_isinteger;
            min_args = 1;
            max_args = 1;
            break;
        case B_ISFINITE:
            code = (void *)tandem_b_isfinite;
            min_args = 1;
            max_args = 1;
            break;
        case B_ISNAN:
            code = (void *)tandem_b_isnan;
            min_args = 1;
            max_args = 1;
            break;
        case B_ISSAFEINTEGER:
            code = (void *)tandem_b_issafeinteger;
            min_args = 1;
            max_args = 1;
            break;
#ifndef TANDEM_ALLOC_TIER
        case B_SETTIMEOUT:
            code = (void *)tandem_b_settimeout_mem;
            flags = FN_BUILTIN | FN_MEM;
            min_args = 1;
            break;
        case B_SETINTERVAL:
            code = (void *)tandem_b_setinterval_mem;
            flags = FN_BUILTIN | FN_MEM;
            min_args = 1;
            break;
        case B_CLEARTIMEOUT:
            code = (void *)tandem_b_cleartimeout;
            min_args = 1;
            max_args = 1;
            break;
        case B_CLEARINTERVAL:
            code = (void *)tandem_b_clearinterval;
            min_args = 1;
            max_args = 1;
            break;
        case B_ENCODEURI:
            code = (void *)tandem_b_encodeuri;
            min_args = 1;
            max_args = 1;
            break;
        case B_ENCODEURICOMPONENT:
            code = (void *)tandem_b_encodeuricomponent;
            min_args = 1;
            max_args = 1;
            break;
        case B_DECODEURI:
            code = (void *)tandem_b_decodeuri;
            min_args = 1;
            max_args = 1;
            break;
        case B_DECODEURICOMPONENT:
            code = (void *)tandem_b_decodeuricomponent;
            min_args = 1;
            max_args = 1;
            break;
#endif
        case B_STRINGRAW:
            code = (void *)tandem_b_stringraw_mem;
            flags = FN_BUILTIN | FN_MEM;
            min_args = 1;
            break;
        case B_STRUCTUREDCLONE:
            code = (void *)tandem_b_structuredclone;
            min_args = 1;
            max_args = 1;
            break;
#ifndef TANDEM_ALLOC_TIER
        case B_PRINTLN:
            code = (void *)tandem_b_println_mem;
            flags = FN_BUILTIN | FN_MEM;
            break;
        case B_CSTR:
            code = (void *)tandem_b_cstr;
            min_args = 1;
            max_args = 1;
            break;
        case B_CSTR_FREE:
            code = (void *)tandem_b_cstrfree;
            min_args = 1;
            max_args = 1;
            break;
        case B_CSTR_TEXT:
            code = (void *)tandem_b_cstrtext;
            min_args = 1;
            max_args = 1;
            break;
        case B_DELAY: code = (void *)tandem_b_delay; min_args = 1; max_args = 1; break;
#endif
        case B_READBYTE: code = (void *)tandem_b_readbyte; min_args = 0; max_args = 0; break;
        case B_WRITEBYTE: code = (void *)tandem_b_writebyte; min_args = 1; max_args = 1; break;
        case B_ASSERT: code = (void *)tandem_b_assert; min_args = 1; max_args = 2; break;
        case B_NUMBER: code = (void *)tandem_b_number; min_args = 1; max_args = 1; break;
        case B_STRING: code = (void *)tandem_b_string; min_args = 1; max_args = 1; break;
        case B_BOOLEAN: code = (void *)tandem_b_boolean; min_args = 1; max_args = 1; break;
        default: return V_UNDEF;
    }
    Value v = tandem_closure_new(code, max_args, flags, 0, min_args, max_args);
    builtin_cache[id] = v;
    return v;
}

// ---- formatting ---------------------------------------------------------

void tandem_buf_add(char **out, size_t *len, size_t *cap, const char *s,
                    size_t n) {
    if (*len + n + 1 > *cap) {
        size_t want = *cap ? *cap * 2 : 64;
        while (want < *len + n + 1) want *= 2;
        *out = (char *)realloc(*out, want);
        *cap = want;
    }
    memcpy(*out + *len, s, n);
    *len += n;
    (*out)[*len] = 0;
}

void tandem_buf_str(char **out, size_t *len, size_t *cap, const char *s) {
    tandem_buf_add(out, len, cap, s, strlen(s));
}

static bool format_holds_values(const Obj *o) {
    return o->tag == T_ARR || o->tag == T_INST || o->tag == T_OBJMAP ||
           o->tag == T_RESULT;
}

static void format_value(Value v, char **out, size_t *len, size_t *cap,
                         bool quoted_strings);

void tandem_format(Value v, char **out, size_t *len, size_t *cap,
                   bool quoted_strings) {
    const Obj *o = is_ptr(v) ? (const Obj *)to_ptr(v) : NULL;
    if (!o || !format_holds_values(o)) {
        format_value(v, out, len, cap, quoted_strings);
        return;
    }
    if (!format_path_push(o)) {
        tandem_buf_str(out, len, cap,
                       format_path_has(o) ? "[Circular]" : "[...]");
        return;
    }
    format_value(v, out, len, cap, quoted_strings);
    format_path_pop();
}

static void format_value(Value v, char **out, size_t *len, size_t *cap,
                         bool quoted_strings) {
    if (is_num(v)) {
        char buf[64];
        tandem_format_double(to_double(v), buf, sizeof buf);
        tandem_buf_str(out, len, cap, buf);
        return;
    }
    if (is_imm(v)) {
        switch (imm_code(v)) {
            case 0: tandem_buf_str(out, len, cap, "false"); return;
            case 1: tandem_buf_str(out, len, cap, "true"); return;
            case 2: tandem_buf_str(out, len, cap, "null"); return;
            case 3: tandem_buf_str(out, len, cap, "undefined"); return;
            case 16: tandem_buf_str(out, len, cap, "Math {}"); return;
            case 17: tandem_buf_str(out, len, cap, "JSON {}"); return;
            case 18: tandem_buf_str(out, len, cap, "Promise {}"); return;
            case 19: tandem_buf_str(out, len, cap, "Date {}"); return;
            case 24: tandem_buf_str(out, len, cap, "net {}"); return;
            case 25: tandem_buf_str(out, len, cap, "http {}"); return;
            case 26: tandem_buf_str(out, len, cap, "ws {}"); return;
            case 27: tandem_buf_str(out, len, cap, "h2 {}"); return;
            case 29: tandem_buf_str(out, len, cap, "os {}"); return;
            default: tandem_buf_str(out, len, cap, "object"); return;
        }
    }
    if (is_sstr(v)) {
        char sb[8];
        uint32_t n = sstr_put_bytes(v, sb);
        if (quoted_strings) {
            tandem_buf_str(out, len, cap, "'");
            for (uint32_t i = 0; i < n; i++) {
                char c = sb[i];
                if (c == '\'' || c == '\\') tandem_buf_add(out, len, cap, "\\", 1);
                if (c == '\n') { tandem_buf_str(out, len, cap, "\\n"); continue; }
                if (c == '\t') { tandem_buf_str(out, len, cap, "\\t"); continue; }
                tandem_buf_add(out, len, cap, &c, 1);
            }
            tandem_buf_str(out, len, cap, "'");
        } else {
            tandem_buf_add(out, len, cap, sb, n);
        }
        return;
    }
    Obj *o = (Obj *)to_ptr(v);
    switch (o->tag) {
        case T_STR: {
            Str *s = (Str *)o;
            if (quoted_strings) {
                tandem_buf_str(out, len, cap, "'");
                for (uint32_t i = 0; i < s->len; i++) {
                    char c = s->data[i];
                    if (c == '\'' || c == '\\') tandem_buf_add(out, len, cap, "\\", 1);
                    if (c == '\n') { tandem_buf_str(out, len, cap, "\\n"); continue; }
                    if (c == '\t') { tandem_buf_str(out, len, cap, "\\t"); continue; }
                    tandem_buf_add(out, len, cap, &c, 1);
                }
                tandem_buf_str(out, len, cap, "'");
            } else {
                tandem_buf_add(out, len, cap, s->data, s->len);
            }
            return;
        }
        case T_REGEX: {
            Regex *r = (Regex *)o;
            tandem_buf_str(out, len, cap, "/");
            tandem_buf_str(out, len, cap, str_view(r->source)->data);
            tandem_buf_str(out, len, cap, "/");
            tandem_buf_str(out, len, cap, str_view(r->flags)->data);
            return;
        }
        case T_ARR: {
            Arr *a = (Arr *)o;
            if (a->len == 0) {
                tandem_buf_str(out, len, cap, "[]");
                return;
            }
            tandem_buf_str(out, len, cap, "[ ");
            for (uint32_t i = 0; i < a->len; i++) {
                if (i) tandem_buf_str(out, len, cap, ", ");
                tandem_format(a->data[i], out, len, cap, true);
            }
            tandem_buf_str(out, len, cap, " ]");
            return;
        }
        case T_RESULT: {
            Result *r = (Result *)o;
            tandem_buf_str(out, len, cap, "{ value: ");
            tandem_format(r->value, out, len, cap, true);
            tandem_buf_str(out, len, cap, ", done: ");
            tandem_buf_str(out, len, cap, r->done ? "true" : "false");
            tandem_buf_str(out, len, cap, " }");
            return;
        }
        case T_FN:
        case T_BOUND:
        case T_MBOUND:
        case T_PARTIAL:
            tandem_buf_str(out, len, cap, "[Function]");
            return;
        case T_CLASS:
            tandem_format_class(v, out, len, cap);
            return;
        case T_INST:
            tandem_format_instance(v, out, len, cap, quoted_strings);
            return;
        case T_OBJMAP: {
            ObjMap *m = (ObjMap *)o;
            if (m->len == 0) {
                tandem_buf_str(out, len, cap, "{}");
                return;
            }
            tandem_buf_str(out, len, cap, "{ ");
            for (uint32_t i = 0; i < m->len; i++) {
                if (i) tandem_buf_str(out, len, cap, ", ");
                tandem_buf_str(out, len, cap, m->keys[i]);
                tandem_buf_str(out, len, cap, ": ");
                tandem_format(m->vals[i], out, len, cap, true);
            }
            tandem_buf_str(out, len, cap, " }");
            return;
        }
        case T_WORD: {
            char buf[32];
            int n = snprintf(buf, sizeof buf, "%llu",
                             (unsigned long long)((WordBox *)o)->bits);
            tandem_buf_add(out, len, cap, buf, (size_t)n);
            return;
        }
        case T_MANUAL: {
            char buf[64];
            snprintf(buf, sizeof buf, "<buffer %u>", ((Manual *)o)->size);
            tandem_buf_str(out, len, cap, buf);
            return;
        }
        case T_CORO:
            tandem_buf_str(out, len, cap, "Coroutine {}");
            return;
        case T_PROMISE:
            tandem_buf_str(out, len, cap, "Promise { <pending> }");
            return;
        default:
            tandem_buf_str(out, len, cap, "object");
            return;
    }
}

static Value typeof_cache[8];

Value tandem_typeof(Value v) {
    Value *cache = typeof_cache;
    if (is_num(v)) {
        if (!cache[0]) cache[0] = tandem_str_new("number", 6);
        return cache[0];
    }
    if (is_imm(v)) {
        uint64_t c = imm_code(v);
        if (c <= 1) {
            if (!cache[1]) cache[1] = tandem_str_new("boolean", 7);
            return cache[1];
        }
        if (c == 3) {
            if (!cache[2]) cache[2] = tandem_str_new("undefined", 9);
            return cache[2];
        }
        if (!cache[3]) cache[3] = tandem_str_new("object", 6);
        return cache[3];
    }
    if (is_sstr(v)) {
        if (!cache[4]) cache[4] = tandem_str_new("string", 6);
        return cache[4];
    }
    Obj *o = (Obj *)to_ptr(v);
    if (o->tag == T_STR) {
        if (!cache[4]) cache[4] = tandem_str_new("string", 6);
        return cache[4];
    }
    if (o->tag == T_WORD) {
        if (!cache[6]) cache[6] = tandem_str_new("word", 4);
        return cache[6];
    }
    if (o->tag == T_FN || o->tag == T_BOUND || o->tag == T_MBOUND ||
        o->tag == T_CLASS || o->tag == T_PARTIAL) {
        if (!cache[5]) cache[5] = tandem_str_new("function", 8);
        return cache[5];
    }
    if (!cache[3]) cache[3] = tandem_str_new("object", 6);
    return cache[3];
}

Value tandem_array_from_range(Value *argv, int from, int argc) {
    int n = argc - from;
    if (n < 0) n = 0;
    Value arr = tandem_array_new((size_t)n + 1);
    Arr *a = as_arr(arr);
    // Written straight into the buffer, so the all-strings flag is not
    // maintained here and the buffer says it does not know.
    if (n > 0) array_block(a)->kind = BLOCK_KIND_BYTES;
    for (int i = 0; i < n; i++) a->data[a->len++] = argv[from + i];
    return arr;
}

// ---- equality -----------------------------------------------------------
bool tandem_strict_eq(Value a, Value b) {
    if (is_word_value(a) && is_word_value(b)) return tandem_word_eq(a, b);
    if (is_num(a) && is_num(b)) {
        double x = to_double(a), y = to_double(b);
        return x == y;
    }
    if (is_str(a) && is_str(b)) return tandem_str_eq(a, b);
    return a == b;
}

static double number_of(Value v) {
    if (is_num(v)) return to_double(v);
    if (v == V_TRUE) return 1.0;
    if (v == V_FALSE || v == V_NULL) return 0.0;
    if (v == V_UNDEF) return NAN;
    if (is_str(v)) {
        Str *s = str_view(v);
        char buf[64];
        uint32_t n = s->len < 63 ? s->len : 63;
        memcpy(buf, s->data, n);
        buf[n] = 0;
        char *end = NULL;
        double d = strtod(buf, &end);
        while (end && (*end == ' ' || *end == '\t' || *end == '\n')) end++;
        if (end == buf || (end && *end)) return NAN;
        return d;
    }
    return NAN;
}

bool tandem_loose_eq(Value a, Value b) {
    if (is_num(a) && is_num(b)) return to_double(a) == to_double(b);
    if (a == b) return true;
    if (is_word_value(a) && is_word_value(b)) return tandem_word_eq(a, b);
    if (is_str(a) && is_str(b)) return tandem_str_eq(a, b);
    if (a == V_NULL || a == V_UNDEF) return b == V_NULL || b == V_UNDEF;
    if (b == V_NULL || b == V_UNDEF) return false;
    if (is_imm(a) && imm_code(a) <= 1) return number_of(a) == number_of(b);
    if (is_imm(b) && imm_code(b) <= 1) return number_of(a) == number_of(b);
    if (is_num(a) && is_str(b)) return to_double(a) == number_of(b);
    if (is_str(a) && is_num(b)) return number_of(a) == to_double(b);
    return false;
}

// ---- start-up -----------------------------------------------------------

void tandem_coro_init(void);

static void check_layout(void) {
    if (offsetof(Str, len) != OFF_STR_LEN || offsetof(Str, data) != OFF_STR_DATA ||
        offsetof(Str, cap) != OFF_STR_CAP || offsetof(Str, seek) != OFF_STR_SEEK ||
        offsetof(Str, cplen) != OFF_STR_CPLEN ||
        offsetof(Arr, len) != OFF_ARR_LEN || offsetof(Arr, data) != OFF_ARR_DATA ||
        offsetof(Cell, v) != OFF_CELL_VALUE ||
        offsetof(Fn, cells) != OFF_FN_CELLS ||
        offsetof(Result, value) != OFF_RESULT_VALUE ||
        offsetof(Result, done) != OFF_RESULT_DONE ||
        offsetof(Inst, klass) != OFF_INST_KLASS ||
        offsetof(Inst, fields) != OFF_INST_FIELDS) {
        fprintf(stderr, "Tandem: runtime layout mismatch with the compiler\n");
        exit(1);
    }
}

// ---- project .env files --------------------------------------------------
//
// A program reads its project's `.env` at start-up into a view that only the
// `env` object exposes. The real environment always wins over the file, the
// file's values are never copied into the process environment (child processes
// do not inherit them), and no value is ever printed or put in an error
// message. A missing or unreadable file loads nothing; a malformed line is
// skipped silently and the rest of the file still loads.

typedef struct {
    char *name;
    char *value;
} DotenvEntry;

static DotenvEntry *dotenv_entries;
static size_t dotenv_count;
static size_t dotenv_cap;

static DotenvEntry *dotenv_find(const char *name) {
    for (size_t i = 0; i < dotenv_count; i++)
        if (strcmp(dotenv_entries[i].name, name) == 0)
            return &dotenv_entries[i];
    return NULL;
}

static bool dotenv_name_char(char c, bool first) {
    if (c == '_' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))
        return true;
    return !first && c >= '0' && c <= '9';
}

static void dotenv_put(const char *name, size_t nlen, const char *value,
                       size_t vlen) {
    if (dotenv_find(name) != NULL) return; // the first definition wins
    char *n = (char *)malloc(nlen + 1);
    char *v = (char *)malloc(vlen + 1);
    if (!n || !v) {
        free(n);
        free(v);
        return;
    }
    memcpy(n, name, nlen);
    n[nlen] = 0;
    memcpy(v, value, vlen);
    v[vlen] = 0;
    if (dotenv_count == dotenv_cap) {
        size_t cap = dotenv_cap ? dotenv_cap * 2 : 16;
        DotenvEntry *grown = (DotenvEntry *)realloc(dotenv_entries,
                                                    cap * sizeof *grown);
        if (!grown) {
            free(n);
            free(v);
            return;
        }
        dotenv_entries = grown;
        dotenv_cap = cap;
    }
    dotenv_entries[dotenv_count].name = n;
    dotenv_entries[dotenv_count].value = v;
    dotenv_count++;
}

static void dotenv_parse_line(char *line) {
    while (*line == ' ' || *line == '\t' || *line == '\r') line++;
    size_t len = strlen(line);
    while (len && (line[len - 1] == '\r' || line[len - 1] == '\n'))
        line[--len] = 0;
    if (!*line || *line == '#') return;
    if (!strncmp(line, "export", 6) && (line[6] == ' ' || line[6] == '\t')) {
        line += 6;
        while (*line == ' ' || *line == '\t') line++;
    }
    char *eq = strchr(line, '=');
    if (!eq) return; // malformed: no assignment
    char *kend = eq;
    while (kend > line && (kend[-1] == ' ' || kend[-1] == '\t')) kend--;
    size_t nlen = (size_t)(kend - line);
    if (nlen == 0) return;
    for (size_t i = 0; i < nlen; i++)
        if (!dotenv_name_char(line[i], i == 0)) return; // malformed name
    char *v = eq + 1;
    while (*v == ' ' || *v == '\t') v++;
    if (*v == '"' || *v == '\'') {
        char quote = *v++;
        size_t cap = strlen(v);
        char *buf = (char *)malloc(cap + 1);
        if (!buf) return;
        size_t out = 0;
        bool closed = false;
        while (*v) {
            if (quote == '"' && *v == '\\' && v[1]) {
                v++;
                switch (*v) {
                    case 'n': buf[out++] = '\n'; break;
                    case 'r': buf[out++] = '\r'; break;
                    case 't': buf[out++] = '\t'; break;
                    case '"': buf[out++] = '"'; break;
                    case '\\': buf[out++] = '\\'; break;
                    default:
                        buf[out++] = '\\';
                        buf[out++] = *v;
                        break;
                }
                v++;
                continue;
            }
            if (*v == quote) {
                closed = true;
                v++;
                break;
            }
            buf[out++] = *v++;
        }
        if (closed) dotenv_put(line, nlen, buf, out);
        free(buf); // an unterminated quote is malformed and skips the line
        return;
    }
    char *hash = v;
    while (*hash) {
        if (*hash == '#' &&
            (hash == v || hash[-1] == ' ' || hash[-1] == '\t'))
            break;
        hash++;
    }
    char *vend = hash;
    while (vend > v &&
           (vend[-1] == ' ' || vend[-1] == '\t' || vend[-1] == '\r'))
        vend--;
    dotenv_put(line, nlen, v, (size_t)(vend - v));
}

static void dotenv_load_file(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return;
    }
    long size = ftell(f);
    if (size < 0 || size > (16L << 20)) {
        fclose(f);
        return;
    }
    rewind(f);
    char *text = (char *)malloc((size_t)size + 1);
    if (!text) {
        fclose(f);
        return;
    }
    size_t got = fread(text, 1, (size_t)size, f);
    text[got] = 0;
    fclose(f);
    char *line = text;
    while (line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        dotenv_parse_line(line);
        line = nl ? nl + 1 : NULL;
    }
    free(text);
}

// The project root is the nearest ancestor holding a `package.tdm` manifest,
// or failing that the nearest holding a `.git` entry.
static bool dotenv_find_root(const char *marker, char *out, size_t outsz) {
    char dir[PATH_MAX];
    if (!getcwd(dir, sizeof dir)) return false;
    for (;;) {
        char path[PATH_MAX];
        int n = snprintf(path, sizeof path, "%s/%s", dir, marker);
        if (n < 0 || (size_t)n >= sizeof path) return false;
        if (access(path, F_OK) == 0) {
            if (strlen(dir) + 1 > outsz) return false;
            strcpy(out, dir);
            return true;
        }
        if (strcmp(dir, "/") == 0 || dir[0] == 0) return false;
        char *slash = strrchr(dir, '/');
        if (!slash) return false;
        if (slash == dir)
            dir[1] = 0;
        else
            *slash = 0;
    }
}

void tandem_dotenv_load(void) {
    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof cwd)) return;
    char path[PATH_MAX];
    // The working directory first, so its definitions win over the root's.
    if (snprintf(path, sizeof path, "%s/.env", cwd) < (int)sizeof path)
        dotenv_load_file(path);
    char root[PATH_MAX];
    if (dotenv_find_root("package.tdm", root, sizeof root) ||
        dotenv_find_root(".git", root, sizeof root)) {
        if (strcmp(root, cwd) != 0 &&
            snprintf(path, sizeof path, "%s/.env", root) < (int)sizeof path)
            dotenv_load_file(path);
    }
}

const char *tandem_env_value(const char *name) {
    const char *v = getenv(name);
    if (v) return v;
    DotenvEntry *e = dotenv_find(name);
    return e ? e->value : NULL;
}

size_t tandem_dotenv_count(void) { return dotenv_count; }

const char *tandem_dotenv_key(size_t index) {
    return index < dotenv_count ? dotenv_entries[index].name : NULL;
}

const char *tandem_dotenv_value_at(size_t index) {
    return index < dotenv_count ? dotenv_entries[index].value : NULL;
}

void tandem_init(void) {
    static char out_buffer[1 << 20];
    // A terminal gets line buffering so animations appear frame by frame;
    // pipes and files stay fully buffered.
    setvbuf(stdout, out_buffer, isatty(1) ? _IOLBF : _IOFBF, sizeof out_buffer);
    check_layout();
    tandem_coro_init();
    tandem_maps_init();
    tandem_errors_init();
    tandem_date_init();
    tandem_builder_init();
    // Roots the collector cannot discover from the stack: cached Values in
    // static state. Generated module globals register themselves.
    tandem_gc_add_root_range(char_cache, 128);
    tandem_gc_add_root_range(latin_cache, LATIN1_COUNT);
    tandem_gc_add_root_range(builtin_cache, BUILTIN_CACHE);
    tandem_gc_add_root_range(typeof_cache, 8);
    tandem_gc_add_root(&tandem_exception_value);
    tandem_gc_add_root(&tandem_argv_value);
    tandem_gc_add_root(&tandem_Map_class);
    tandem_gc_add_root(&tandem_Set_class);
    tandem_gc_add_root(&tandem_Error_class);
    tandem_gc_add_root(&tandem_TypeError_class);
    tandem_gc_add_root(&tandem_RangeError_class);
    tandem_gc_add_root(&tandem_SyntaxError_class);
    tandem_gc_add_root(&tandem_ReferenceError_class);
    tandem_gc_add_root(&tandem_EvalError_class);
    tandem_gc_add_root(&tandem_URIError_class);
    tandem_gc_add_root(&tandem_AggregateError_class);
    tandem_gc_add_root(&tandem_Date_class);
    tandem_gc_add_root(&tandem_Builder_class);
#ifndef TANDEM_ALLOC_TIER
    tandem_dotenv_load();
#endif
}

// ---- exceptions ----------------------------------------------------------
// The pending exception lives in two globals the compiler emits; these
// helpers are for runtime code that raises, parks or clears it.

void tandem_throw(Value v) {
    // A runtime-raised exception belongs to the statement that called into the
    // runtime, and one re-raised from a rejected promise belongs to the await
    // that took it: either way the statement in flight is the span to keep.
    // A `throw` statement records its own span in generated code and does not
    // come through here.
    tandem_exc_line = tandem_here_line;
    tandem_exc_col = tandem_here_col;
    tandem_exc_file = tandem_here_file;
    tandem_exception_value = v;
    tandem_exception_flag = 1;
}

// Parks an exception that already recorded where it was raised: the coroutine
// that leaves with one hands it to its caller (or to nobody) without moving
// the span.
void tandem_rethrow(Value v) {
    tandem_exception_value = v;
    tandem_exception_flag = 1;
}

Value tandem_exception_take(void) {
    tandem_exception_flag = 0;
    Value v = tandem_exception_value;
    tandem_exception_value = V_UNDEF;
    return v;
}

void tandem_uncaught(void) {
    char *buf = NULL;
    size_t len = 0, cap = 0;
    // An `Error` already carries where it was made: its first line is the
    // text, the rest is the stack, and the throw site below would repeat the
    // first frame of it.
    if (tandem_is_error(tandem_exception_value)) {
        Value text = tandem_error_to_string(tandem_exception_value);
        fprintf(stderr, "Uncaught exception: %s\n", str_view(text)->data);
        Value stack = tandem_error_stack(tandem_exception_value);
        const char *s = str_view(stack)->data;
        const char *nl = strchr(s, '\n');
        if (nl) fprintf(stderr, "%s\n", nl + 1);
        fflush(stderr);
        exit(1);
    }
    tandem_format(tandem_exception_value, &buf, &len, &cap, true);
    tandem_where_exception(stderr);
    fprintf(stderr, "Uncaught exception: %s\n", buf ? buf : "undefined");
    fflush(stderr);
    free(buf);
    exit(1);
}

// ---- manual memory -------------------------------------------------------
//
// The automatic side of the memory model is the arena (never freed, reclaimed
// at exit, with the collector above reusing dead blocks). These functions are
// the manual side: blocks come from the system allocator, are released on
// demand, and every access is checked against the block's liveness and
// bounds. Freed headers are kept (24 bytes each) so that a use after free or
// a double free is a clean error and not a corruption.

bool is_manual(Value v) {
    return is_ptr(v) && ((Obj *)to_ptr(v))->tag == T_MANUAL;
}

static Manual *as_manual(Value v, int line, int col) {
    if (!is_manual(v))
        tandem_panic_value("Type error: expected a buffer but got ", v, "", line, col);
    return (Manual *)to_ptr(v);
}

static Manual *manual_alive(Value v, int line, int col) {
    Manual *m = as_manual(v, line, col);
    if (m->state != MANUAL_ALIVE)
        tandem_panic("Use after free: this buffer has already been freed", line, col);
    return m;
}

Value tandem_manual_alloc(double size, int line, int col) {
    if (!(size >= 0) || size > 1e9)
        tandem_panic("Range error: invalid buffer size", line, col);
    size_t n = (size_t)size;
    Manual *m = (Manual *)malloc(sizeof(Manual));
    if (!m) tandem_panic("Out of memory", line, col);
    m->h.tag = T_MANUAL;
    m->h.size = (uint32_t)sizeof(Manual);
    m->size = (uint32_t)n;
    m->state = MANUAL_ALIVE;
    m->data = (uint8_t *)calloc(n ? n : 1, 1);
    if (!m->data) tandem_panic("Out of memory", line, col);
    m->owned = 1;
    m->pad = 0;
    return ptr_value(m);
}

void tandem_manual_free(Value buf, int line, int col) {
    Manual *m = as_manual(buf, line, col);
    if (m->state != MANUAL_ALIVE)
        tandem_panic("Double free: this buffer has already been freed", line, col);
    if (!m->owned)
        tandem_panic("Type error: cannot free a buffer view; only memory.alloc owns "
                     "its bytes",
                     line, col);
    free(m->data);
    m->data = NULL;
    m->state = MANUAL_FREED;
}

double tandem_manual_size(Value buf, int line, int col) {
    return (double)manual_alive(buf, line, col)->size;
}

Value tandem_buffer_length(Value buf, int line, int col) {
    return from_double(tandem_manual_size(buf, line, col));
}

static size_t manual_offset(Manual *m, double offset, size_t width, int line, int col) {
    if (!(offset >= 0) || offset != offset || offset > 1e9)
        tandem_panic("Range error: invalid buffer offset", line, col);
    size_t at = (size_t)offset;
    if (width > m->size || at > m->size - width)
        tandem_panic("Range error: buffer access is out of bounds", line, col);
    return at;
}

// The typed surface requires a whole offset; the older byte calls keep their
// truncating behaviour so no existing program changes meaning.
static size_t buffer_offset(Manual *m, double offset, size_t width, int line,
                            int col) {
    if (!(offset >= 0) || offset != offset || offset != (double)(size_t)offset)
        tandem_panic("Range error: buffer offset must be a whole number", line, col);
    return manual_offset(m, offset, width, line, col);
}

double tandem_manual_read(Value buf, double offset, int line, int col) {
    Manual *m = manual_alive(buf, line, col);
    size_t at = manual_offset(m, offset, 1, line, col);
    return (double)m->data[at];
}

void tandem_manual_write(Value buf, double offset, double byte, int line, int col) {
    Manual *m = manual_alive(buf, line, col);
    size_t at = manual_offset(m, offset, 1, line, col);
    if (!(byte >= 0) || byte > 255)
        tandem_panic("Range error: a byte is between 0 and 255", line, col);
    m->data[at] = (uint8_t)byte;
}

Value tandem_manual_read_string(Value buf, double offset, double len, int line,
                                int col) {
    Manual *m = manual_alive(buf, line, col);
    size_t n = (len < 0 || len != len) ? 0 : (size_t)len;
    size_t at = manual_offset(m, offset, n, line, col);
    return tandem_str_new((const char *)m->data + at, n);
}

void tandem_manual_write_string(Value buf, double offset, Value text, int line,
                                int col) {
    Manual *m = manual_alive(buf, line, col);
    Str *s = str_view(tandem_str_from_value(text));
    size_t at = manual_offset(m, offset, s->len, line, col);
    memcpy(m->data + at, s->data, s->len);
}

// Reads a little-endian integer of `width` bytes at `offset`. The typed method
// checks the width and the whole-offset rule before reaching this.
static uint64_t buffer_load_le(const uint8_t *p, int width) {
    uint64_t v = 0;
    for (int i = 0; i < width; i++) v |= (uint64_t)p[i] << (8 * i);
    return v;
}

static void buffer_store_le(uint8_t *p, int width, uint64_t v) {
    for (int i = 0; i < width; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static bool buffer_width(int width) {
    return width == 1 || width == 2 || width == 4 || width == 8;
}

Value tandem_buffer_get(Value buf, int width, double offset, int line, int col) {
    Manual *m = manual_alive(buf, line, col);
    if (!buffer_width(width))
        tandem_panic("Range error: the buffer slot width must be 1, 2, 4 or 8 bytes",
                     line, col);
    size_t at = buffer_offset(m, offset, (size_t)width, line, col);
    uint64_t v = buffer_load_le(m->data + at, width);
    if (width == 8) return tandem_word_from_u64(v);
    return from_double((double)v);
}

void tandem_buffer_set(Value buf, int width, double offset, Value value, int line,
                       int col) {
    Manual *m = manual_alive(buf, line, col);
    if (!buffer_width(width))
        tandem_panic("Range error: the buffer slot width must be 1, 2, 4 or 8 bytes",
                     line, col);
    size_t at = buffer_offset(m, offset, (size_t)width, line, col);
    uint64_t v = 0;
    if (width == 8) {
        if (!is_word_value(value))
            tandem_panic_value("Type error: a 64-bit buffer slot expects a word but got ",
                               value, "", line, col);
        v = ((WordBox *)to_ptr(value))->bits;
    } else {
        if (!is_num(value))
            tandem_panic_value("Type error: a buffer slot expects a number but got ",
                               value, "", line, col);
        double d = to_double(value);
        double hi = width == 1 ? 255.0 : width == 2 ? 65535.0 : 4294967295.0;
        if (!(d >= 0) || d != d || d != floor(d) || d > hi)
            tandem_panic("Range error: the buffer value is out of range for this slot",
                         line, col);
        v = (uint64_t)d;
    }
    buffer_store_le(m->data + at, width, v);
}

Value tandem_buffer_get_ptr(Value buf, double offset, int line, int col) {
#ifndef TANDEM_ALLOC_TIER
    Manual *m = manual_alive(buf, line, col);
    size_t at = buffer_offset(m, offset, 8, line, col);
    uint64_t v = buffer_load_le(m->data + at, 8);
    return tandem_ffi_ptr_view((void *)(uintptr_t)v);
#else
    (void)buf; (void)offset; (void)line; (void)col;
    tandem_panic("Type error: a pointer is not available in the alloc tier", line, col);
    return V_UNDEF;
#endif
}

void tandem_buffer_set_ptr(Value buf, double offset, Value p, int line, int col) {
#ifndef TANDEM_ALLOC_TIER
    Manual *m = manual_alive(buf, line, col);
    if (!is_ptr(p) || ((Obj *)to_ptr(p))->tag != T_FOREIGN)
        tandem_panic_value("Type error: setPtr expects a pointer but got ", p, "",
                           line, col);
    size_t at = buffer_offset(m, offset, 8, line, col);
    uint64_t v = (uint64_t)(uintptr_t)tandem_ffi_ptr_value(p);
    buffer_store_le(m->data + at, 8, v);
#else
    (void)buf; (void)offset; (void)p; (void)line; (void)col;
    tandem_panic("Type error: a pointer is not available in the alloc tier", line, col);
#endif
}

Value tandem_ptr_to_word(Value p, int line, int col) {
#ifndef TANDEM_ALLOC_TIER
    if (!is_ptr(p) || ((Obj *)to_ptr(p))->tag != T_FOREIGN)
        tandem_panic_value("Type error: a word can only hold a pointer but got ", p,
                           "", line, col);
    return tandem_word_from_u64((uint64_t)(uintptr_t)tandem_ffi_ptr_value(p));
#else
    (void)p; (void)line; (void)col;
    tandem_panic("Type error: a pointer is not available in the alloc tier", line, col);
    return V_UNDEF;
#endif
}

Value tandem_word_to_ptr(Value w, int line, int col) {
#ifndef TANDEM_ALLOC_TIER
    if (!is_word_value(w))
        tandem_panic_value("Type error: a pointer can only come from a word but got ",
                           w, "", line, col);
    return tandem_ffi_ptr_view((void *)(uintptr_t)tandem_word_bits(w));
#else
    (void)w; (void)line; (void)col;
    tandem_panic("Type error: a pointer is not available in the alloc tier", line, col);
    return V_UNDEF;
#endif
}

Value tandem_manual_view(Value address, double size, int line, int col) {
    if (!(size >= 0) || size != size || size != (double)(size_t)size || size > 1e9)
        tandem_panic("Range error: invalid buffer size", line, col);
#ifndef TANDEM_ALLOC_TIER
    if (!is_ptr(address) || ((Obj *)to_ptr(address))->tag != T_FOREIGN)
        tandem_panic_value("Type error: memory.view expects a pointer but got ",
                           address, "", line, col);
    void *p = tandem_ffi_ptr_value(address);
#else
    (void)address;
    tandem_panic("Type error: a pointer is not available in the alloc tier", line, col);
    void *p = NULL;
#endif
    if (!p && size > 0)
        tandem_panic("Range error: memory.view got a null pointer with a non-zero length",
                     line, col);
    Manual *m = (Manual *)malloc(sizeof(Manual));
    if (!m) tandem_panic("Out of memory", line, col);
    m->h.tag = T_MANUAL;
    m->h.size = (uint32_t)sizeof(Manual);
    m->size = (uint32_t)size;
    m->state = MANUAL_ALIVE;
    m->data = (uint8_t *)p;
    m->owned = 0;
    m->pad = 0;
    return ptr_value(m);
}

Value tandem_buffer_ptr(Value buf, int line, int col) {
    Manual *m = manual_alive(buf, line, col);
#ifndef TANDEM_ALLOC_TIER
    return tandem_ffi_ptr_view(m->data);
#else
    tandem_panic("Type error: a pointer is not available in the alloc tier", line, col);
    return V_UNDEF;
#endif
}

// ---- exact 64-bit words --------------------------------------------------

bool is_word_value(Value v) {
    return is_ptr(v) && ((Obj *)to_ptr(v))->tag == T_WORD;
}

static WordBox *word_box(Value v) {
    return (WordBox *)to_ptr(v);
}

Value tandem_word_from_u64(uint64_t bits) {
    WordBox *w = (WordBox *)tandem_alloc(sizeof(WordBox));
    w->h.tag = T_WORD;
    w->h.size = (uint32_t)sizeof(WordBox);
    w->bits = bits;
    return ptr_value(w);
}

uint64_t tandem_word_bits(Value v) { return is_word_value(v) ? word_box(v)->bits : 0; }

static uint64_t word_arg(Value v, const char *op, int line, int col) {
    if (!is_word_value(v))
        tandem_panic_value("Type error: expected a word for the operand but got ", v, "",
                           line, col);
    return word_box(v)->bits;
}

Value tandem_word_from_number(Value v, int line, int col) {
    if (!is_num(v))
        tandem_panic_value("Type error: a word can only be made from a number, got ", v,
                           "", line, col);
    double d = to_double(v);
    if (!(d >= 0) || d != d || d != floor(d) || d >= 18446744073709551616.0) {
        char msg[160];
        snprintf(msg, sizeof msg,
                 "Type error: %g cannot be converted to a word; a word holds whole "
                 "numbers from 0 to 2^64-1",
                 d);
        tandem_panic(msg, line, col);
    }
    return tandem_word_from_u64((uint64_t)d);
}

double tandem_word_to_number(Value w, int bits, int is_signed, int line, int col) {
    uint64_t u = word_arg(w, "conversion", line, col);
    double d = (double)u;
    bool exact = d < 18446744073709551616.0 && (uint64_t)d == u;
    const char *tname = bits == 0 ? "f64"
                         : bits == 8 ? (is_signed ? "i8" : "u8")
                         : bits == 16 ? (is_signed ? "i16" : "u16")
                         : bits == 32 ? (is_signed ? "i32" : "u32")
                                      : (is_signed ? "i64" : "u64");
    if (!exact) {
        char msg[192];
        snprintf(msg, sizeof msg,
                 "Type error: the word %llu cannot be held exactly by %s",
                 (unsigned long long)u, tname);
        tandem_panic(msg, line, col);
    }
    bool in_range = true;
    if (bits != 0) {
        if (is_signed) {
            double hi = bits == 8 ? 127.0 : bits == 16 ? 32767.0
                       : bits == 32 ? 2147483647.0
                                    : 9223372036854775807.0;
            in_range = d <= hi;
        } else {
            double hi = bits == 8 ? 255.0 : bits == 16 ? 65535.0
                       : bits == 32 ? 4294967295.0
                                    : 18446744073709551615.0;
            in_range = d <= hi;
        }
    }
    if (!in_range) {
        char msg[192];
        snprintf(msg, sizeof msg,
                 "Type error: the word %llu is out of range for %s",
                 (unsigned long long)u, tname);
        tandem_panic(msg, line, col);
    }
    return d;
}

// The own backend's std tier keeps every value boxed, so the word-to-number
// conversion needs a Value answer beside the raw double one.
Value tandem_word_to_value(Value w, int bits, int is_signed, int line, int col) {
    return from_double(tandem_word_to_number(w, bits, is_signed, line, col));
}

Value tandem_word_add(Value a, Value b) {
    uint64_t x = word_arg(a, "+", 0, 0), y = word_arg(b, "+", 0, 0);
    return tandem_word_from_u64(x + y);
}
Value tandem_word_sub(Value a, Value b) {
    uint64_t x = word_arg(a, "-", 0, 0), y = word_arg(b, "-", 0, 0);
    return tandem_word_from_u64(x - y);
}
Value tandem_word_mul(Value a, Value b) {
    uint64_t x = word_arg(a, "*", 0, 0), y = word_arg(b, "*", 0, 0);
    return tandem_word_from_u64(x * y);
}
Value tandem_word_div(Value a, Value b, int line, int col) {
    uint64_t x = word_arg(a, "/", line, col), y = word_arg(b, "/", line, col);
    if (y == 0) tandem_panic("Range error: word division by zero", line, col);
    return tandem_word_from_u64(x / y);
}
Value tandem_word_mod(Value a, Value b, int line, int col) {
    uint64_t x = word_arg(a, "%", line, col), y = word_arg(b, "%", line, col);
    if (y == 0) tandem_panic("Range error: word division by zero", line, col);
    return tandem_word_from_u64(x % y);
}
Value tandem_word_and(Value a, Value b) {
    return tandem_word_from_u64(word_arg(a, "&", 0, 0) & word_arg(b, "&", 0, 0));
}
Value tandem_word_or(Value a, Value b) {
    return tandem_word_from_u64(word_arg(a, "|", 0, 0) | word_arg(b, "|", 0, 0));
}
Value tandem_word_xor(Value a, Value b) {
    return tandem_word_from_u64(word_arg(a, "^", 0, 0) ^ word_arg(b, "^", 0, 0));
}
Value tandem_word_not(Value a) { return tandem_word_from_u64(~word_arg(a, "~", 0, 0)); }
Value tandem_word_shl(Value a, Value b) {
    uint64_t x = word_arg(a, "<<", 0, 0), n = word_arg(b, "<<", 0, 0);
    return tandem_word_from_u64(n >= 64 ? 0 : x << n);
}
Value tandem_word_shr(Value a, Value b) {
    uint64_t x = word_arg(a, ">>", 0, 0), n = word_arg(b, ">>", 0, 0);
    return tandem_word_from_u64(n >= 64 ? 0 : x >> n);
}
int32_t tandem_word_cmp(Value a, Value b) {
    uint64_t x = word_arg(a, "compare", 0, 0), y = word_arg(b, "compare", 0, 0);
    return x < y ? -1 : x > y ? 1 : 0;
}
bool tandem_word_eq(Value a, Value b) {
    return word_arg(a, "==", 0, 0) == word_arg(b, "==", 0, 0);
}

// ---- dynamic import ------------------------------------------------------

// A specifier is a path: relative ones resolve against the importing
// module's directory, a missing extension becomes ".tdm", and "." / ".."
// components are folded. realpath then makes the result comparable with the
// canonical paths the compiler recorded.
static bool path_has_extension(const char *path) {
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    return strchr(base, '.') != NULL;
}

static void resolve_module_path(const char *from_dir, const char *spec, char *out,
                                size_t cap) {
    char joined[PATH_MAX * 2];
    if (spec[0] == '/')
        snprintf(joined, sizeof joined, "%s", spec);
    else
        snprintf(joined, sizeof joined, "%s/%s", from_dir && *from_dir ? from_dir : ".",
                 spec);
    if (!path_has_extension(joined)) {
        size_t len = strlen(joined);
        snprintf(joined + len, sizeof joined - len, ".tdm");
    }

    char norm[PATH_MAX * 2];
    size_t len = 0;
    if (joined[0] == '/') norm[len++] = '/';
    const char *p = joined;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *start = p;
        while (*p && *p != '/') p++;
        size_t n = (size_t)(p - start);
        if (n == 1 && start[0] == '.') continue;
        if (n == 2 && start[0] == '.' && start[1] == '.') {
            if (len > 1) {
                if (norm[len - 1] == '/') len--;
                while (len > 0 && norm[len - 1] != '/') len--;
            }
            continue;
        }
        if (len > 0 && norm[len - 1] != '/') {
            if (len + 1 < sizeof norm) norm[len++] = '/';
        }
        if (len + n < sizeof norm) {
            memcpy(norm + len, start, n);
            len += n;
        }
    }
    if (len == 0) norm[len++] = '.';
    norm[len] = 0;

    char *canon = realpath(norm, NULL);
    if (canon) {
        snprintf(out, cap, "%s", canon);
        free(canon);
    } else {
        snprintf(out, cap, "%s", norm);
    }
}

Value tandem_dynamic_import(Value spec, const char *from_dir, const char **paths,
                            TandemNsFn *fns, int n) {
    Value text = is_str(spec) ? spec : tandem_str_from_value(spec);
    Str *s = str_view(text);
    char resolved[PATH_MAX * 2];
    resolve_module_path(from_dir, s->data, resolved, sizeof resolved);
    for (int i = 0; i < n; i++) {
        if (strcmp(resolved, paths[i]) != 0) continue;
        Value ns = fns[i](V_UNDEF, 0, V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF, V_UNDEF,
                          V_UNDEF);
        return tandem_promise_resolved(ns);
    }
    char msg[PATH_MAX * 2 + 64];
    int len = snprintf(msg, sizeof msg, "Cannot find module '%s'", s->data);
    return tandem_promise_rejected(tandem_str_new(msg, (size_t)len));
}
