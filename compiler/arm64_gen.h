// Tandem's own arm64 code generator over the instruction encoder.
//
// This is the core-subset lowering from canonical IR: functions, i32/i64/word
// arithmetic and comparisons, f64 arithmetic/comparisons and int<->double
// conversions, branches, direct and indirect calls, returns, loads/stores, and
// frames shaped by arm64_prologue/arm64_epilogue. It emits
// instruction words plus a textual listing and records symbol calls and global
// addresses as relocations. `arm64_macho.c` turns that output into a Mach-O
// object; linking stays for a later S6 unit.

#ifndef TANDEM_ARM64_GEN_H
#define TANDEM_ARM64_GEN_H

#include "tandemc.h"
#include "ir.h"

typedef enum {
    ARM64_RELOC_BRANCH26 = 0,
    ARM64_RELOC_PAGE21,
    ARM64_RELOC_PAGEOFF12
} Arm64RelocKind;

typedef struct {
    char *name;
    size_t word;
    size_t nwords;
    bool is_internal;
} Arm64Func;

typedef struct {
    uint32_t *words;
    size_t nwords;
    size_t capwords;
    Buf listing;
    struct Arm64Reloc {
        size_t word;
        char *symbol;
        Arm64RelocKind kind;
    } *relocs;
    size_t nrelocs;
    size_t caprelocs;
    Arm64Func *funcs;
    size_t nfuncs;
    size_t capfuncs;
} Arm64Code;

void arm64_code_init(Arm64Code *c);
void arm64_code_free(Arm64Code *c);

// Lower a module to arm64 words and a listing. Returns false on an IR form
// outside the core subset or an encoding arm64.c refuses.
bool arm64_emit_module(const IrModule *m, Arm64Code *out);

#endif
