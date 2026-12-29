// Tandem's v5.1 tiny executable writer.
//
// Takes the own backend's assembly for a core-tier program and writes a
// freestanding ELF64 executable with one PT_LOAD segment, no section headers
// and no external linker. A program whose whole result is a constant exit
// status takes an 80-byte header-overlapping layout; everything else is
// laid out with its code, read-only constants, writable data and zeroed
// storage in that same single segment.

#ifndef TANDEM_TINY_H
#define TANDEM_TINY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ir.h"

// If `main` computes a constant exit status without calling, loading or
// storing, sets *status and returns true. Used for the 80-byte layout.
bool tiny_const_exit(const IrModule *m, int *status);

// Writes the 80-byte exit-only ELF64 for `status` to `path`.
bool tiny_write_exit_only(const char *path, int status, char *err, size_t errcap);

// Writes the whole-program single-segment ELF64 for `asm_text` to `path`.
bool tiny_write_executable(const char *path, const char *asm_text, char *err,
                           size_t errcap);

#endif
