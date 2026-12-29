// The own backend's assembly-to-ELF64-object step.
//
// compiler/x64.c emits GAS-style text for the frame-slot code generator.
// This module turns that text into an ELF64 relocatable object directly, using
// our own x86-64 instruction encoder (compiler/x64asm.c) and the ELF writer
// (compiler/elf.c): no external assembler, no clang. Directives the emitter
// uses (.text/.data/.bss/.section/.globl/.type/.size/.balign/.zero/.byte) are
// interpreted here; local label references are resolved inside their section
// and every other reference becomes a PC32/PLT32 relocation.

#ifndef TANDEM_OWNOBJ_H
#define TANDEM_OWNOBJ_H

#include <stdbool.h>
#include <stddef.h>

#include "elf.h"

// Assembles `text` into an in-memory ELF64 object description. Returns false
// with a sentence in `err` when the text holds a form the assembler does not
// know.
bool own_assemble(const char *text, ElfObject *out, char *err, size_t errcap);

// Assembles `text` into an ELF64 object at `obj_path`. Returns false with a
// sentence in `err` when the text holds a form the assembler does not know.
bool own_assemble_object(const char *text, const char *obj_path, char *err, size_t errcap);

#endif
