// Tandem's own arm64 code generator over the instruction encoder.
//
// This is the core-subset lowering from canonical IR: functions, i32/i64/word
// arithmetic and comparisons, branches, direct and indirect calls, returns,
// loads/stores, and frames shaped by arm64_prologue/arm64_epilogue. It emits
// instruction words plus a textual listing and records unresolved symbol calls
// as relocations. Object writing and linking stay for later S6 units.

#ifndef TANDEM_ARM64_GEN_H
#define TANDEM_ARM64_GEN_H

#include "tandemc.h"
#include "ir.h"

typedef struct {
    uint32_t *words;
    size_t nwords;
    size_t capwords;
    Buf listing;
    struct Arm64Reloc {
        size_t word;
        char *symbol;
    } *relocs;
    size_t nrelocs;
    size_t caprelocs;
} Arm64Code;

void arm64_code_init(Arm64Code *c);
void arm64_code_free(Arm64Code *c);

// Lower a module to arm64 words and a listing. Returns false on an IR form
// outside the core subset or an encoding arm64.c refuses.
bool arm64_emit_module(const IrModule *m, Arm64Code *out);

#endif
