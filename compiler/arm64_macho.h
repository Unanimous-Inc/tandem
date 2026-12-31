// From canonical IR to an arm64 Mach-O relocatable object.
//
// This is the join between the arm64 code generator and the Mach-O writer:
// function bodies become __TEXT,__text, defined globals become
// __DATA,__const or __DATA,__data, code references become BRANCH26, PAGE21
// and PAGEOFF12 relocations, and symbolic pointer initialisers become
// UNSIGNED relocations in the data section.

#ifndef TANDEM_ARM64_MACHO_H
#define TANDEM_ARM64_MACHO_H

#include "arm64_gen.h"
#include "macho.h"

// Build a Mach-O object from a module and the arm64 code emitted from it.
bool arm64_macho_build(const IrModule *m, const Arm64Code *code, MachObject *out,
                       char *err, size_t errcap);

// Lower a module with arm64_emit_module and turn the result into a Mach-O
// object. This is the end-to-end IR -> arm64 -> MH_OBJECT path.
bool arm64_macho_emit(const IrModule *m, MachObject *out, char *err, size_t errcap);

// The same path, written straight to a file with macho_write.
bool arm64_macho_write(const IrModule *m, const char *path, char *err, size_t errcap);

#endif
