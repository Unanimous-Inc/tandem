// ELF64 relocatable object writer for the own x86-64 backend.
//
// The emitter fills sections with machine code and data, defines symbols and
// records relocations; elf_build lays out the file the way ld.lld and readelf
// expect it, synthesising .symtab, .strtab, .shstrtab and one .rela.<section>
// per section that has relocations.

#ifndef TANDEM_ELF_H
#define TANDEM_ELF_H

#include <stddef.h>
#include <stdint.h>

typedef struct ElfObj ElfObj;

typedef enum {
    ELF_LOCAL = 0,
    ELF_GLOBAL = 1,
    ELF_WEAK = 2,
} ElfBind;

typedef enum {
    ELF_NOTYPE = 0,
    ELF_OBJECT = 1,
    ELF_FUNC = 2,
    ELF_SECTION = 3,
} ElfType;

typedef enum {
    ELF_SHT_PROGBITS = 1,
    ELF_SHT_SYMTAB = 2,
    ELF_SHT_STRTAB = 3,
    ELF_SHT_RELA = 4,
    ELF_SHT_NOBITS = 8,
} ElfSecType;

#define ELF_SHF_WRITE 0x1u
#define ELF_SHF_ALLOC 0x2u
#define ELF_SHF_EXECINSTR 0x4u
#define ELF_SHF_INFO_LINK 0x40u

// x86-64 relocation types the backend emits.
enum {
    ELF_R_X86_64_64 = 1,
    ELF_R_X86_64_PC32 = 2,
    ELF_R_X86_64_PLT32 = 4,
    ELF_R_X86_64_GOTPCREL = 9,
    ELF_R_X86_64_32 = 10,
    ELF_R_X86_64_32S = 11,
    ELF_R_X86_64_GOTPCRELX = 41,
    ELF_R_X86_64_REX_GOTPCRELX = 42,
};

ElfObj *elf_new(void);
void elf_free(ElfObj *obj);
const char *elf_error(const ElfObj *obj);

// Section handles are 1-based; 0 is the reserved null section. -1 is an error.
int elf_add_section(ElfObj *obj, const char *name, uint32_t type, uint64_t flags,
                    uint64_t align);
int elf_add_text(ElfObj *obj, const char *name, const void *bytes, size_t len);
int elf_add_rodata(ElfObj *obj, const char *name, const void *bytes, size_t len);
int elf_add_data(ElfObj *obj, const char *name, const void *bytes, size_t len);
int elf_add_bss(ElfObj *obj, const char *name, size_t size, uint64_t align);
int elf_gnu_stack(ElfObj *obj);

// Append bytes; returns the offset they start at, or UINT64_MAX on error.
uint64_t elf_append(ElfObj *obj, int sec, const void *bytes, size_t len);
// Append zero bytes (grows a NOBITS section's size without file bytes).
uint64_t elf_reserve(ElfObj *obj, int sec, size_t len);
// Pad the section to a multiple of align; returns the new end offset.
uint64_t elf_align(ElfObj *obj, int sec, uint64_t align);
uint64_t elf_section_size(const ElfObj *obj, int sec);

// Symbol handles are indices into the object's symbol list; 0 is the null
// symbol. A defined symbol's value is its offset inside sec. Undefined symbols
// may be global or weak.
int elf_define_sym(ElfObj *obj, int sec, const char *name, uint64_t offset,
                   uint64_t size, ElfBind bind, ElfType type);
int elf_undef_sym(ElfObj *obj, const char *name, ElfBind bind, ElfType type);
int elf_section_sym(ElfObj *obj, int sec);

int elf_reloc(ElfObj *obj, int sec, uint64_t offset, int sym, uint32_t type,
              int64_t addend);

// The complete object image. The caller owns the returned buffer.
uint8_t *elf_build(const ElfObj *obj, size_t *len_out);
int elf_write(const ElfObj *obj, const char *path);

#endif
