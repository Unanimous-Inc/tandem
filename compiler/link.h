// Direct linking without a C compiler driver (docs/without-llvm.md §4).
//
// The own backend's objects are ELF64 files written by compiler/elf.c; the
// final link must not start clang, so the driver produces the linker's own
// argument list: the C runtime startup objects and the dynamic linker path,
// which clang would otherwise add. The linker is GNU ld unless `TANDEM_LLD`
// names another one.

#ifndef TANDEM_LINK_H
#define TANDEM_LINK_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    const char *out_path;
    const char *const *objects;  // program and runtime objects, in order
    int nobjects;
    const char *const *lib_dirs; // each becomes -L<dir> and -rpath <dir>
    int nlib_dirs;
    const char *const *libs;     // "-l<name>" or a path to a library file
    int nlibs;
    const char *const *flags;    // extra linker flags, placed after -o
    int nflags;
    bool shared;                 // link a relocatable shared object instead of a PIE
    const char *version_script;  // optional --version-script file
} LldLink;

// Link an x86-64 ELF64 PIE executable by driving the linker directly.
// `TANDEM_LLD` names the linker when it is set; otherwise GNU `ld` is taken
// from PATH.
// Returns 0 on success, the linker's exit status when it ran and refused, and
// -1 when the link could not start (`err` receives the sentence).
int lld_link(const LldLink *spec, char *err, size_t errcap);

// The linker executable lld_link would run.
const char *lld_link_tool(void);

#endif
