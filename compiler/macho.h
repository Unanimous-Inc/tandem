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
    TMACH_MH_EXECUTE = 2,
    TMACH_CPU_TYPE_ARM64 = 0x0100000c,
    TMACH_CPU_SUBTYPE_ARM64_ALL = 0,
};

// load commands
enum {
    TMACH_LC_SEGMENT_64 = 0x19,
    TMACH_LC_SYMTAB = 0x2,
    TMACH_LC_DYSYMTAB = 0xb,
    TMACH_LC_BUILD_VERSION = 0x32,
    TMACH_LC_LOAD_DYLINKER = 0x0e,
    TMACH_LC_MAIN = 0x80000028,
    TMACH_LC_CODE_SIGNATURE = 0x1d,
};

// mach_header_64 file flags
enum {
    TMACH_MH_NOUNDEFS = 0x1,
    TMACH_MH_DYLDLINK = 0x4,
    TMACH_MH_TWOLEVEL = 0x80,
    TMACH_MH_PIE = 0x200000,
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

// arm64 r_type values for relocation_info
enum {
    TMACH_RELOC_UNSIGNED = 0,
    TMACH_RELOC_SUBTRACTOR = 1,
    TMACH_RELOC_BRANCH26 = 2,
    TMACH_RELOC_PAGE21 = 3,
    TMACH_RELOC_PAGEOFF12 = 4,
};

// One relocation entry of a section. Non-scattered is the arm64 form: a
// reference to a symbol (`symbol` >= 0, r_extern 1) or, when `symbol` is -1, to
// a section by its 1-based ordinal (`target_section`). A scattered entry
// (`scattered` != 0) has no symbol and carries the target address in `value`;
// ld64 refuses scattered relocations for arm64, so it is only for objects that
// need the classic x86 form.
typedef struct {
    uint64_t offset;      // byte offset inside the section
    uint32_t type;        // TMACH_RELOC_*
    int32_t symbol;       // index into obj->symbols, or -1 for a section target
    uint32_t target_section; // 1-based section ordinal when symbol < 0
    uint64_t value;       // r_value of a scattered entry
    uint8_t pcrel;        // 1 when the field is PC-relative
    uint8_t length;       // log2 of the field width: 2 for 4 bytes, 3 for 8
    uint8_t scattered;    // 1 to emit the scattered relocation form
} MachReloc;

VEC_DECL(MachRelocVec, MachReloc);

typedef struct {
    const char *segname;   // segment, at most 15 bytes, e.g. "__TEXT"
    const char *sectname;  // section, at most 15 bytes, e.g. "__text"
    uint32_t flags;        // TMACH_S_*
    uint64_t align;        // byte alignment, a power of two; 0 means 1
    uint64_t size;         // used for S_ZEROFILL; otherwise the length of data
    Buf data;
    MachRelocVec relocs;   // relocation entries; empty when the section has none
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

// A fixed fixture object: __TEXT,__text with arm64 code and branch/page
// relocations, __DATA,__const holding a message and __DATA,__data holding
// pointer and difference slots, with local, global, weak and undefined
// symbols. No arm64 code generator is needed to build it.
void macho_fixture(MachObject *obj);

// Print a Mach-O object the way `tandem objdump` prints an ELF one. Returns 0 on
// success, 1 on a malformed file.
int macho_dump(const char *path, const unsigned char *buf, size_t len);

#endif
