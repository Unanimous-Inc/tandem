// ELF64 relocatable objects: our own writer and reader.
//
// The own backend's x86-64 emitter (compiler/x64.c) produces sections, symbols
// and relocations in memory; this module turns that description into an ELF64
// ET_REL file and reads one back for `tandem objdump`. The constants are our
// own so the compiler builds on hosts without <elf.h>.

#ifndef TANDEM_ELF_H
#define TANDEM_ELF_H

#include "tandemc.h"

// e_type, e_machine
enum {
    TELF_ET_REL = 1,
    TELF_EM_X86_64 = 62,
    TELF_EM_AARCH64 = 183,
};

// sh_type
enum {
    TELF_SHT_NULL = 0,
    TELF_SHT_PROGBITS = 1,
    TELF_SHT_SYMTAB = 2,
    TELF_SHT_STRTAB = 3,
    TELF_SHT_RELA = 4,
    TELF_SHT_NOTE = 7,
    TELF_SHT_NOBITS = 8,
};

// sh_flags
enum {
    TELF_SHF_WRITE = 0x1,
    TELF_SHF_ALLOC = 0x2,
    TELF_SHF_EXECINSTR = 0x4,
    TELF_SHF_MERGE = 0x10,
    TELF_SHF_STRINGS = 0x20,
    TELF_SHF_INFO_LINK = 0x40,
    TELF_SHF_LINK_ORDER = 0x80,
    TELF_SHF_OS_NONCONFORMING = 0x100,
    TELF_SHF_GROUP = 0x200,
    TELF_SHF_TLS = 0x400,
};

// st_info: binding and type
enum {
    TELF_STB_LOCAL = 0,
    TELF_STB_GLOBAL = 1,
    TELF_STB_WEAK = 2,
    TELF_STT_NOTYPE = 0,
    TELF_STT_OBJECT = 1,
    TELF_STT_FUNC = 2,
    TELF_STT_SECTION = 3,
    TELF_STT_FILE = 4,
    TELF_STV_DEFAULT = 0,
    TELF_STV_INTERNAL = 1,
    TELF_STV_HIDDEN = 2,
    TELF_STV_PROTECTED = 3,
};

// Special section indices a symbol may name instead of an object section.
#define TELF_SHN_UNDEF (-1)
#define TELF_SHN_ABS (-2)

// x86-64 relocation types this writer names; the reader prints them.
enum {
    TELF_R_X86_64_NONE = 0,
    TELF_R_X86_64_64 = 1,
    TELF_R_X86_64_PC32 = 2,
    TELF_R_X86_64_GOT32 = 3,
    TELF_R_X86_64_PLT32 = 4,
    TELF_R_X86_64_GOTPCREL = 9,
    TELF_R_X86_64_32 = 10,
    TELF_R_X86_64_32S = 11,
    TELF_R_X86_64_16 = 12,
    TELF_R_X86_64_PC16 = 13,
    TELF_R_X86_64_8 = 14,
    TELF_R_X86_64_PC8 = 15,
    TELF_R_X86_64_PC64 = 24,
    TELF_R_X86_64_SIZE32 = 32,
    TELF_R_X86_64_SIZE64 = 33,
    TELF_R_X86_64_GOTPCRELX = 41,
    TELF_R_X86_64_REX_GOTPCRELX = 42,
};

typedef struct {
    const char *name;  // section name, e.g. ".text"
    uint32_t type;     // TELF_SHT_*
    uint64_t flags;    // TELF_SHF_*
    uint64_t align;    // power of two; defaults to 1 when 0
    uint64_t size;     // used for SHT_NOBITS; otherwise the length of data
    Buf data;
} ElfSection;

typedef struct {
    const char *name;
    int section;       // index into obj->sections, or TELF_SHN_UNDEF / TELF_SHN_ABS
    uint64_t value;    // byte offset inside the section
    uint64_t size;
    uint8_t type;      // TELF_STT_*
    uint8_t bind;      // TELF_STB_*
    uint8_t visibility; // TELF_STV_*
} ElfSymbol;

typedef struct {
    int section;       // index of the section whose bytes the relocation patches
    uint64_t offset;   // byte offset inside that section
    const char *symbol; // a defined/undefined symbol name, or a section name
    uint32_t type;     // TELF_R_X86_64_*
    int64_t addend;
} ElfReloc;

VEC_DECL(ElfSectionVec, ElfSection);
VEC_DECL(ElfSymbolVec, ElfSymbol);
VEC_DECL(ElfRelocVec, ElfReloc);

typedef struct {
    ElfSectionVec sections;
    ElfSymbolVec symbols;
    ElfRelocVec relocs;
    uint16_t machine;  // 0 means TELF_EM_X86_64
} ElfObject;

// Write `obj` as a little-endian ELF64 relocatable object at `path`.
// `err` receives a sentence on failure. Returns true when the file was written.
bool elf_write(const char *path, const ElfObject *obj, char *err, size_t errcap);

// A fixed two-function fixture object used by tests/elf.sh: its `.text` makes
// two syscalls and calls a helper that writes "own object\n" through a
// RIP-relative reference, `.data` holds an absolute pointer into `.rodata`,
// and `.bss` reserves scratch space. No libc, so ld.lld links it on its own.
void elf_fixture(ElfObject *obj);

// `tandem objdump [--write-fixture <path>] <file.o>...`
int objdump_command(int argc, char **argv);

#endif
