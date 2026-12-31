// 64-bit arm64 Mach-O executables: our own writer.
//
// Takes the section/symbol/relocation model produced for the arm64 object
// writer and lays it out as an MH_EXECUTE: __PAGEZERO, __TEXT with the headers
// and __text, __DATA with __const/__data, __LINKEDIT with the symbol table and
// an ad-hoc code signature, and LC_MAIN pointing at the requested entry.
// Internal branch and page relocations are resolved; unresolved external
// references are refused until dynamic binding is implemented.

#ifndef TANDEM_MACHO_EXEC_H
#define TANDEM_MACHO_EXEC_H

#include "arm64_gen.h"
#include "macho.h"

bool macho_exec_build(const MachObject *obj, const char *entry, Buf *out,
                      char *err, size_t errcap);

bool macho_exec_write(const char *path, const MachObject *obj, const char *entry,
                      char *err, size_t errcap);

bool arm64_macho_exec_build(const IrModule *m, const char *entry, Buf *out,
                            char *err, size_t errcap);

bool arm64_macho_exec_write(const IrModule *m, const char *entry, const char *path,
                            char *err, size_t errcap);

#endif
