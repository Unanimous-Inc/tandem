// 64-bit Mach-O relocatable objects: our own writer.
//
// The own backend's arm64 emitter will produce sections and symbols in memory;
// this module turns that description into a Mach-O 64-bit MH_OBJECT file
// (mach_header_64, LC_SEGMENT_64 per segment, LC_SYMTAB, LC_BUILD_VERSION,
// section_64 entries, nlist_64 symbols and the string table). The constants
// are our own so the compiler builds on hosts without <mach-o/loader.h>.

#ifndef TANDEM_MACHO_H
#define TANDEM_MACHO_H

#include "tandemc.h"

// magic, filetype, cputype
enum {
    TMACH_MAGIC_64 = 0xfeedfacf,
    TMACH_MH_OBJECT = 1,
    TMACH_CPU_TYPE_ARM64 = 0x0100000c,
    TMACH_CPU_SUBTYPE_ARM64_ALL = 0,
};

// load commands
enum {
    TMACH_LC_SEGMENT_64 = 0x19,
    TMACH_LC_SYMTAB = 0x2,
    TMACH_LC_BUILD_VERSION = 0x32,
};

// platform values for LC_BUILD_VERSION
enum {
    TMACH_PLATFORM_MACOS = 1,
};

// section flags: the low byte is the section type, the high bits are attributes
enum {
    TMACH_S_REGULAR = 0,
    TMACH_S_ZEROFILL = 1,
    TMACH_S_ATTR_SOME_INSTRUCTIONS = 0x00000400,
    TMACH_S_ATTR_PURE_INSTRUCTIONS = 0x80000000,
};

// nlist_64 n_type bits and n_desc weak flags
enum {
    TMACH_N_UNDF = 0x00,
    TMACH_N_SECT = 0x0e,
    TMACH_N_EXT = 0x01,
    TMACH_N_WEAK_DEF = 0x0080,
    TMACH_N_WEAK_REF = 0x0040,
};

// symbol bindings in the source model
enum {
    TMACH_BIND_LOCAL = 0,
    TMACH_BIND_GLOBAL = 1,
    TMACH_BIND_WEAK = 2,
};

typedef struct {
    const char *segname;   // segment, at most 15 bytes, e.g. "__TEXT"
    const char *sectname;  // section, at most 15 bytes, e.g. "__text"
    uint32_t flags;        // TMACH_S_*
    uint64_t align;        // byte alignment, a power of two; 0 means 1
    uint64_t size;         // used for S_ZEROFILL; otherwise the length of data
    Buf data;
} MachSection;

typedef struct {
    const char *name;
    int section;           // index into obj->sections, or -1 for undefined
    uint64_t value;        // byte offset inside the section
    uint64_t size;
    uint8_t bind;          // TMACH_BIND_*
} MachSymbol;

VEC_DECL(MachSectionVec, MachSection);
VEC_DECL(MachSymbolVec, MachSymbol);

typedef struct {
    MachSectionVec sections;
    MachSymbolVec symbols;
    uint32_t platform;     // LC_BUILD_VERSION platform; 0 means macOS
    uint32_t minos;        // X.Y packed as (X << 16) | (Y << 8)
    uint32_t sdk;
} MachObject;

// Write `obj` as a little-endian 64-bit Mach-O relocatable object at `path`.
// `err` receives a sentence on failure. Returns true when the file was written.
bool macho_write(const char *path, const MachObject *obj, char *err, size_t errcap);

// A fixed fixture object: __TEXT,__text with an arm64 entry and helper,
// __DATA,__const holding a message and __DATA,__data holding a pointer slot,
// with local, global, weak and undefined symbols. No arm64 code generator is
// needed to build it.
void macho_fixture(MachObject *obj);

// Print a Mach-O object the way `tandem objdump` prints an ELF one. Returns 0 on
// success, 1 on a malformed file.
int macho_dump(const char *path, const unsigned char *buf, size_t len);

#endif
