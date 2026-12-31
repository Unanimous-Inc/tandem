// ELF64 object reader: `tandem objdump`.
//
// Prints one object's header, sections, symbols and relocations in a stable
// text form. The writer is proved against this reader and against `readelf`
// in tests/elf.sh; this file reads bytes off the disk and trusts nothing it
// has not bounds-checked.

#include "elf.h"
#include "macho.h"

typedef struct {
    const unsigned char *bytes;
    size_t len;
} FileBytes;

static bool rd_u16(const FileBytes *f, uint64_t at, uint16_t *out) {
    if (at > f->len || f->len - at < 2) return false;
    *out = (uint16_t)(f->bytes[at] | ((uint16_t)f->bytes[at + 1] << 8));
    return true;
}

static bool rd_u32(const FileBytes *f, uint64_t at, uint32_t *out) {
    if (at > f->len || f->len - at < 4) return false;
    *out = (uint32_t)f->bytes[at] | ((uint32_t)f->bytes[at + 1] << 8) |
           ((uint32_t)f->bytes[at + 2] << 16) | ((uint32_t)f->bytes[at + 3] << 24);
    return true;
}

static bool rd_u64(const FileBytes *f, uint64_t at, uint64_t *out) {
    uint32_t lo, hi;
    if (!rd_u32(f, at, &lo) || !rd_u32(f, at + 4, &hi)) return false;
    *out = (uint64_t)lo | ((uint64_t)hi << 32);
    return true;
}

static const char *section_type_name(uint32_t t) {
    switch (t) {
    case TELF_SHT_NULL: return "NULL";
    case TELF_SHT_PROGBITS: return "PROGBITS";
    case TELF_SHT_SYMTAB: return "SYMTAB";
    case TELF_SHT_STRTAB: return "STRTAB";
    case TELF_SHT_RELA: return "RELA";
    case TELF_SHT_NOTE: return "NOTE";
    case TELF_SHT_NOBITS: return "NOBITS";
    case 5: return "HASH";
    case 6: return "DYNAMIC";
    case 9: return "REL";
    case 10: return "SHLIB";
    case 11: return "DYNSYM";
    case 14: return "INIT_ARRAY";
    case 15: return "FINI_ARRAY";
    case 16: return "PREINIT_ARRAY";
    case 17: return "GROUP";
    case 18: return "SYMTAB_SHNDX";
    default: return NULL;
    }
}

static void section_flags_str(uint64_t flags, char out[16]) {
    int n = 0;
    if (flags & TELF_SHF_WRITE) out[n++] = 'W';
    if (flags & TELF_SHF_ALLOC) out[n++] = 'A';
    if (flags & TELF_SHF_EXECINSTR) out[n++] = 'X';
    if (flags & TELF_SHF_MERGE) out[n++] = 'M';
    if (flags & TELF_SHF_STRINGS) out[n++] = 'S';
    if (flags & TELF_SHF_INFO_LINK) out[n++] = 'I';
    if (flags & TELF_SHF_LINK_ORDER) out[n++] = 'L';
    if (flags & TELF_SHF_OS_NONCONFORMING) out[n++] = 'O';
    if (flags & TELF_SHF_GROUP) out[n++] = 'G';
    if (flags & TELF_SHF_TLS) out[n++] = 'T';
    if (n == 0) out[n++] = '-';
    out[n] = 0;
}

static const char *sym_type_name(uint8_t t) {
    switch (t) {
    case TELF_STT_NOTYPE: return "NOTYPE";
    case TELF_STT_OBJECT: return "OBJECT";
    case TELF_STT_FUNC: return "FUNC";
    case TELF_STT_SECTION: return "SECTION";
    case TELF_STT_FILE: return "FILE";
    default: return NULL;
    }
}

static const char *sym_bind_name(uint8_t b) {
    switch (b) {
    case TELF_STB_LOCAL: return "LOCAL";
    case TELF_STB_GLOBAL: return "GLOBAL";
    case TELF_STB_WEAK: return "WEAK";
    default: return NULL;
    }
}

static const char *sym_vis_name(uint8_t v) {
    switch (v) {
    case TELF_STV_DEFAULT: return "DEFAULT";
    case TELF_STV_INTERNAL: return "INTERNAL";
    case TELF_STV_HIDDEN: return "HIDDEN";
    case TELF_STV_PROTECTED: return "PROTECTED";
    default: return NULL;
    }
}

static const char *reloc_type_name(uint32_t t) {
    switch (t) {
    case TELF_R_X86_64_NONE: return "R_X86_64_NONE";
    case TELF_R_X86_64_64: return "R_X86_64_64";
    case TELF_R_X86_64_PC32: return "R_X86_64_PC32";
    case TELF_R_X86_64_GOT32: return "R_X86_64_GOT32";
    case TELF_R_X86_64_PLT32: return "R_X86_64_PLT32";
    case TELF_R_X86_64_GOTPCREL: return "R_X86_64_GOTPCREL";
    case TELF_R_X86_64_32: return "R_X86_64_32";
    case TELF_R_X86_64_32S: return "R_X86_64_32S";
    case TELF_R_X86_64_16: return "R_X86_64_16";
    case TELF_R_X86_64_PC16: return "R_X86_64_PC16";
    case TELF_R_X86_64_8: return "R_X86_64_8";
    case TELF_R_X86_64_PC8: return "R_X86_64_PC8";
    case TELF_R_X86_64_PC64: return "R_X86_64_PC64";
    case TELF_R_X86_64_SIZE32: return "R_X86_64_SIZE32";
    case TELF_R_X86_64_SIZE64: return "R_X86_64_SIZE64";
    case TELF_R_X86_64_GOTPCRELX: return "R_X86_64_GOTPCRELX";
    case TELF_R_X86_64_REX_GOTPCRELX: return "R_X86_64_REX_GOTPCRELX";
    default: return NULL;
    }
}

typedef struct {
    uint32_t name_off;
    uint8_t info, other;
    uint16_t shndx;
    uint64_t value, size;
    const char *name;
} ViewSym;

static bool read_file(const char *path, unsigned char **out, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    long n = ftell(f);
    if (n < 0) {
        fclose(f);
        return false;
    }
    rewind(f);
    unsigned char *buf = (unsigned char *)malloc((size_t)n + 1);
    if (!buf) {
        fclose(f);
        return false;
    }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    if (got != (size_t)n) {
        free(buf);
        return false;
    }
    *out = buf;
    *out_len = got;
    return true;
}

static const char *str_at(const unsigned char *tab, uint64_t tab_len, uint32_t off) {
    if (!tab || off >= tab_len) return NULL;
    uint64_t i = off;
    while (i < tab_len && tab[i]) i++;
    if (i >= tab_len) return NULL; // unterminated
    return (const char *)(tab + off);
}

// Reads one section header table entry into an array of the fields objdump
// prints. Returns false when the file is truncated.
typedef struct {
    uint32_t name_off;
    uint32_t type;
    uint64_t flags;
    uint64_t addr, offset, size;
    uint32_t link, info;
    uint64_t align, entsize;
} ViewSec;

static bool parse_sections(const FileBytes *f, ViewSec *secs, uint64_t shoff, uint32_t shnum,
                           uint32_t shentsize) {
    if (shentsize < 64) return false;
    for (uint32_t i = 0; i < shnum; i++) {
        uint64_t at = shoff + (uint64_t)i * shentsize;
        ViewSec *s = &secs[i];
        if (at > f->len || f->len - at < 64) return false;
        rd_u32(f, at + 0, &s->name_off);
        rd_u32(f, at + 4, &s->type);
        rd_u64(f, at + 8, &s->flags);
        rd_u64(f, at + 16, &s->addr);
        rd_u64(f, at + 24, &s->offset);
        rd_u64(f, at + 32, &s->size);
        rd_u32(f, at + 40, &s->link);
        rd_u32(f, at + 44, &s->info);
        rd_u64(f, at + 48, &s->align);
        rd_u64(f, at + 56, &s->entsize);
        if (s->type != TELF_SHT_NOBITS && s->type != TELF_SHT_NULL) {
            if (s->offset > f->len || f->len - s->offset < s->size) return false;
        }
    }
    return true;
}

static int macho_dump_object(const char *path, const unsigned char *buf, size_t len);

static int dump_object(const char *path, const unsigned char *buf, size_t len) {
    FileBytes f = {buf, len};
    if (len >= 4 && buf[0] == 0xcf && buf[1] == 0xfa && buf[2] == 0xed && buf[3] == 0xfe)
        return macho_dump_object(path, buf, len);
    if (len < 64 || memcmp(buf, "\x7f" "ELF", 4) != 0) {
        fprintf(stderr, "tandem objdump: %s: not an ELF or Mach-O file\n", path);
        return 1;
    }
    if (buf[4] != 2) {
        fprintf(stderr, "tandem objdump: %s: not a 64-bit ELF file (class %u)\n", path, buf[4]);
        return 1;
    }
    if (buf[5] != 1) {
        fprintf(stderr, "tandem objdump: %s: not a little-endian ELF file (data %u)\n", path,
                buf[5]);
        return 1;
    }
    uint16_t e_type, e_machine, e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum,
        e_shstrndx;
    uint64_t e_shoff;
    if (!rd_u16(&f, 16, &e_type) || !rd_u16(&f, 18, &e_machine) || !rd_u64(&f, 40, &e_shoff) ||
        !rd_u16(&f, 52, &e_ehsize) || !rd_u16(&f, 54, &e_phentsize) ||
        !rd_u16(&f, 56, &e_phnum) || !rd_u16(&f, 58, &e_shentsize) ||
        !rd_u16(&f, 60, &e_shnum) || !rd_u16(&f, 62, &e_shstrndx)) {
        fprintf(stderr, "tandem objdump: %s: truncated ELF header\n", path);
        return 1;
    }
    if (e_shoff == 0 || e_shnum == 0 || e_shentsize < 64) {
        fprintf(stderr, "tandem objdump: %s: no section header table\n", path);
        return 1;
    }
    ViewSec *secs = calloc(e_shnum, sizeof(ViewSec));
    if (!secs) {
        fprintf(stderr, "tandem objdump: out of memory\n");
        return 1;
    }
    if (!parse_sections(&f, secs, e_shoff, e_shnum, e_shentsize)) {
        fprintf(stderr, "tandem objdump: %s: section header table is truncated or a section "
                        "runs past the file\n", path);
        free(secs);
        return 1;
    }
    if (e_shstrndx >= e_shnum) {
        fprintf(stderr, "tandem objdump: %s: section name table index %u is out of range\n",
                path, e_shstrndx);
        free(secs);
        return 1;
    }
    const unsigned char *shstr = buf + secs[e_shstrndx].offset;
    uint64_t shstr_len = secs[e_shstrndx].size;
    const char *shstr_name = str_at(shstr, shstr_len, secs[e_shstrndx].name_off);
    if (!shstr_name) {
        fprintf(stderr, "tandem objdump: %s: invalid section name table\n", path);
        free(secs);
        return 1;
    }

    printf("file: %s\n", path);
    printf("format: ELF64\n");
    printf("machine: %s\n",
           e_machine == TELF_EM_X86_64 ? "x86-64"
           : e_machine == TELF_EM_AARCH64 ? "aarch64"
                                          : "unknown");
    printf("type: %s\n", e_type == TELF_ET_REL ? "REL" : "other");

    printf("sections: %u\n", e_shnum);
    for (uint32_t i = 0; i < e_shnum; i++) {
        const ViewSec *s = &secs[i];
        const char *name = str_at(shstr, shstr_len, s->name_off);
        if (!name) name = "<bad-name>";
        char flags[16];
        section_flags_str(s->flags, flags);
        const char *tname = section_type_name(s->type);
        printf("  [%u] %s type=%s flags=%s size=0x%" PRIx64 " align=%" PRIu64
               " offset=0x%" PRIx64 " link=%u info=%u entsize=%" PRIu64 "\n",
               i, i == 0 ? "(null)" : name, tname ? tname : "?",
               flags, s->size, s->align, s->offset, s->link, s->info, s->entsize);
    }

    // The symbol table, if there is one. Every SECTION-typed symtab is read
    // in order; Tandem objects carry one.
    int symtab_no = -1;
    for (uint32_t i = 1; i < e_shnum; i++)
        if (secs[i].type == TELF_SHT_SYMTAB) {
            symtab_no = (int)i;
            break;
        }
    ViewSym *syms = NULL;
    uint32_t nsyms = 0;
    const unsigned char *strtab = NULL;
    uint64_t strtab_len = 0;
    if (symtab_no >= 0) {
        const ViewSec *st = &secs[symtab_no];
        uint64_t entsize = st->entsize ? st->entsize : 24;
        if (entsize != 24) {
            fprintf(stderr, "tandem objdump: %s: unsupported symbol entry size %" PRIu64 "\n",
                    path, entsize);
            free(secs);
            return 1;
        }
        nsyms = (uint32_t)(st->size / 24);
        syms = calloc(nsyms ? nsyms : 1, sizeof(ViewSym));
        if (!syms) {
            fprintf(stderr, "tandem objdump: out of memory\n");
            free(secs);
            return 1;
        }
        if (st->link >= e_shnum) {
            fprintf(stderr, "tandem objdump: %s: symbol string table index %u is out of range\n",
                    path, st->link);
            free(syms);
            free(secs);
            return 1;
        }
        strtab = buf + secs[st->link].offset;
        strtab_len = secs[st->link].size;
        for (uint32_t i = 0; i < nsyms; i++) {
            uint64_t at = st->offset + (uint64_t)i * 24;
            ViewSym *y = &syms[i];
            rd_u32(&f, at + 0, &y->name_off);
            y->info = buf[at + 4];
            y->other = buf[at + 5];
            rd_u16(&f, at + 6, &y->shndx);
            rd_u64(&f, at + 8, &y->value);
            rd_u64(&f, at + 16, &y->size);
            y->name = y->name_off ? str_at(strtab, strtab_len, y->name_off) : NULL;
        }
        printf("symbols: %u\n", nsyms);
        for (uint32_t i = 0; i < nsyms; i++) {
            const ViewSym *y = &syms[i];
            char label[256];
            uint8_t type = y->info & 0xf;
            uint8_t bind = y->info >> 4;
            if (i == 0 && !y->name) {
                snprintf(label, sizeof(label), "(null)");
            } else if (y->name) {
                snprintf(label, sizeof(label), "%s", y->name);
            } else if (type == TELF_STT_SECTION && y->shndx > 0 && y->shndx < e_shnum) {
                const char *sn = str_at(shstr, shstr_len, secs[y->shndx].name_off);
                snprintf(label, sizeof(label), "(section %s)", sn ? sn : "<bad-name>");
            } else {
                snprintf(label, sizeof(label), "(null)");
            }
            const char *tn = sym_type_name(type);
            const char *bn = sym_bind_name(bind);
            const char *vn = sym_vis_name(y->other & 3);
            char where[256];
            if (y->shndx == 0) snprintf(where, sizeof(where), "UNDEF");
            else if (y->shndx == 0xfff1) snprintf(where, sizeof(where), "ABS");
            else if (y->shndx == 0xfff2) snprintf(where, sizeof(where), "COMMON");
            else if (y->shndx < e_shnum) {
                const char *sn = str_at(shstr, shstr_len, secs[y->shndx].name_off);
                snprintf(where, sizeof(where), "section=%s", sn ? sn : "<bad-name>");
            } else snprintf(where, sizeof(where), "shndx=%u", y->shndx);
            printf("  [%u] %s type=%s bind=%s vis=%s %s value=0x%" PRIx64 " size=0x%" PRIx64 "\n",
                   i, label, tn ? tn : "?", bn ? bn : "?", vn ? vn : "?", where, y->value,
                   y->size);
        }
    } else {
        printf("symbols: 0\n");
    }

    // Relocation sections, in section order.
    uint32_t nrel = 0;
    for (uint32_t i = 1; i < e_shnum; i++)
        if (secs[i].type == TELF_SHT_RELA) nrel += (uint32_t)(secs[i].size / 24);
    printf("relocations: %u\n", nrel);
    for (uint32_t i = 1; i < e_shnum; i++) {
        const ViewSec *rs = &secs[i];
        if (rs->type != TELF_SHT_RELA) continue;
        const char *rname = str_at(shstr, shstr_len, rs->name_off);
        const char *target =
            rs->info < e_shnum ? str_at(shstr, shstr_len, secs[rs->info].name_off) : NULL;
        printf("  %s target=%s:\n", rname ? rname : "<bad-name>", target ? target : "?");
        uint32_t count = (uint32_t)(rs->size / 24);
        for (uint32_t j = 0; j < count; j++) {
            uint64_t at = rs->offset + (uint64_t)j * 24;
            uint64_t r_off, r_info, r_add;
            rd_u64(&f, at, &r_off);
            rd_u64(&f, at + 8, &r_info);
            rd_u64(&f, at + 16, &r_add);
            uint32_t symi = (uint32_t)(r_info >> 32);
            uint32_t rtype = (uint32_t)(r_info & 0xffffffffu);
            const char *sym_name = "?";
            if (syms && symi < nsyms) {
                const ViewSym *y = &syms[symi];
                if (y->name && y->name[0]) sym_name = y->name;
                else if ((y->info & 0xf) == TELF_STT_SECTION && y->shndx > 0 &&
                         y->shndx < e_shnum) {
                    const char *sn = str_at(shstr, shstr_len, secs[y->shndx].name_off);
                    if (sn) sym_name = sn;
                }
            }
            const char *rt = reloc_type_name(rtype);
            char rtbuf[32];
            if (!rt) snprintf(rtbuf, sizeof(rtbuf), "R_X86_64_%u", rtype);
            printf("    offset=0x%" PRIx64 " type=%s symbol=%s addend=%" PRId64 "\n", r_off,
                   rt ? rt : rtbuf, sym_name, (int64_t)r_add);
        }
    }
    free(syms);
    free(secs);
    return 0;
}


// ---- Mach-O 64 reader ----------------------------------------------------

typedef struct {
    char segname[17];
    char sectname[17];
    uint64_t addr, size;
    uint32_t offset, align, flags;
    uint32_t reloff, nreloc;
} MachViewSec;

static void macho_name16(const unsigned char *p, char out[17]) {
    int n = 0;
    while (n < 16 && p[n]) {
        out[n] = (char)p[n];
        n++;
    }
    out[n] = 0;
}

static const char *macho_cpu_name(uint32_t c) {
    switch (c) {
    case 0x0100000c: return "arm64";
    case 0x01000007: return "x86-64";
    default: return "unknown";
    }
}

static const char *macho_cmd_name(uint32_t c) {
    switch (c) {
    case TMACH_LC_SEGMENT_64: return "LC_SEGMENT_64";
    case TMACH_LC_SYMTAB: return "LC_SYMTAB";
    case TMACH_LC_DYSYMTAB: return "LC_DYSYMTAB";
    case TMACH_LC_BUILD_VERSION: return "LC_BUILD_VERSION";
    case TMACH_LC_LOAD_DYLINKER: return "LC_LOAD_DYLINKER";
    case TMACH_LC_MAIN: return "LC_MAIN";
    case TMACH_LC_CODE_SIGNATURE: return "LC_CODE_SIGNATURE";
    default: return "LC_UNKNOWN";
    }
}

static const char *macho_reloc_name(uint32_t t) {
    switch (t) {
    case TMACH_RELOC_UNSIGNED: return "UNSIGNED";
    case TMACH_RELOC_SUBTRACTOR: return "SUBTRACTOR";
    case TMACH_RELOC_BRANCH26: return "BRANCH26";
    case TMACH_RELOC_PAGE21: return "PAGE21";
    case TMACH_RELOC_PAGEOFF12: return "PAGEOFF12";
    default: return "UNKNOWN";
    }
}

static const char *macho_sym_type_name(uint8_t t) {
    switch (t & 0x0e) {
    case TMACH_N_UNDF: return "UNDF";
    case TMACH_N_SECT: return "SECT";
    default: return "OTHER";
    }
}

static const char *macho_sym_bind_name(uint8_t t, uint16_t desc) {
    if (!(t & TMACH_N_EXT)) return "LOCAL";
    if (desc & (TMACH_N_WEAK_DEF | TMACH_N_WEAK_REF)) return "WEAK";
    return "GLOBAL";
}

static int macho_dump_object(const char *path, const unsigned char *buf, size_t len) {
    FileBytes f = {buf, len};
    if (len < 32) {
        fprintf(stderr, "tandem objdump: %s: truncated Mach-O header\n", path);
        return 1;
    }
    uint32_t magic, cputype, cpusubtype, filetype, ncmds, sizeofcmds, hflags, reserved;
    rd_u32(&f, 0, &magic);
    rd_u32(&f, 4, &cputype);
    rd_u32(&f, 8, &cpusubtype);
    rd_u32(&f, 12, &filetype);
    rd_u32(&f, 16, &ncmds);
    rd_u32(&f, 20, &sizeofcmds);
    rd_u32(&f, 24, &hflags);
    rd_u32(&f, 28, &reserved);
    printf("file: %s\n", path);
    printf("format: Mach-O 64\n");
    printf("machine: %s\n", macho_cpu_name(cputype));
    printf("type: %s\n",
           filetype == TMACH_MH_OBJECT   ? "OBJECT"
           : filetype == TMACH_MH_EXECUTE ? "EXECUTE"
                                           : "other");
    printf("subtype: 0x%x flags=0x%x reserved=%u\n", cpusubtype, hflags, reserved);
    printf("commands: %u sizeofcmds=%u\n", ncmds, sizeofcmds);
    if (32 + (uint64_t)sizeofcmds > len) {
        fprintf(stderr, "tandem objdump: %s: load commands run past the file\n", path);
        return 1;
    }
    MachViewSec *secs = NULL;
    int nsec = 0, secCap = 0;
    uint32_t symoff = 0, nsyms = 0, stroff = 0, strsize = 0;
    bool haveSymtab = false;
    uint64_t at = 32;
    for (uint32_t i = 0; i < ncmds; i++) {
        uint32_t cmd, cmdsize;
        if (!rd_u32(&f, at, &cmd) || !rd_u32(&f, at + 4, &cmdsize) || cmdsize < 8 ||
            at + cmdsize > len) {
            fprintf(stderr, "tandem objdump: %s: bad load command %u\n", path, i);
            free(secs);
            return 1;
        }
        if (cmd == TMACH_LC_SEGMENT_64) {
            if (cmdsize < 72) {
                fprintf(stderr, "tandem objdump: %s: short LC_SEGMENT_64\n", path);
                free(secs);
                return 1;
            }
            char segname[17];
            macho_name16(buf + at + 8, segname);
            uint64_t vmaddr, vmsize, fileoff, filesize;
            uint32_t maxprot, initprot, nsects, sflags;
            rd_u64(&f, at + 24, &vmaddr);
            rd_u64(&f, at + 32, &vmsize);
            rd_u64(&f, at + 40, &fileoff);
            rd_u64(&f, at + 48, &filesize);
            rd_u32(&f, at + 56, &maxprot);
            rd_u32(&f, at + 60, &initprot);
            rd_u32(&f, at + 64, &nsects);
            rd_u32(&f, at + 68, &sflags);
            if (72 + (uint64_t)nsects * 80 > cmdsize) {
                fprintf(stderr, "tandem objdump: %s: segment sections run past the command\n",
                        path);
                free(secs);
                return 1;
            }
            printf("  %s segname=%s vmaddr=0x%" PRIx64 " vmsize=0x%" PRIx64
                   " fileoff=0x%" PRIx64 " filesize=0x%" PRIx64
                   " maxprot=%u initprot=%u nsects=%u flags=0x%x\n",
                   macho_cmd_name(cmd), segname, vmaddr, vmsize, fileoff, filesize, maxprot,
                   initprot, nsects, sflags);
            for (uint32_t j = 0; j < nsects; j++) {
                uint64_t sa = at + 72 + (uint64_t)j * 80;
                if (nsec == secCap) {
                    secCap = secCap ? secCap * 2 : 8;
                    secs = realloc(secs, (size_t)secCap * sizeof *secs);
                }
                MachViewSec *s = &secs[nsec++];
                macho_name16(buf + sa, s->sectname);
                macho_name16(buf + sa + 16, s->segname);
                rd_u64(&f, sa + 32, &s->addr);
                rd_u64(&f, sa + 40, &s->size);
                rd_u32(&f, sa + 48, &s->offset);
                rd_u32(&f, sa + 52, &s->align);
                rd_u32(&f, sa + 56, &s->reloff);
                rd_u32(&f, sa + 60, &s->nreloc);
                rd_u32(&f, sa + 64, &s->flags);
                printf("    section=%s,%s addr=0x%" PRIx64 " size=0x%" PRIx64
                       " offset=0x%x align=%u flags=0x%x\n",
                       s->segname, s->sectname, s->addr, s->size, s->offset, s->align,
                       s->flags);
            }
        } else if (cmd == TMACH_LC_SYMTAB) {
            if (cmdsize < 24) {
                fprintf(stderr, "tandem objdump: %s: short LC_SYMTAB\n", path);
                free(secs);
                return 1;
            }
            rd_u32(&f, at + 8, &symoff);
            rd_u32(&f, at + 12, &nsyms);
            rd_u32(&f, at + 16, &stroff);
            rd_u32(&f, at + 20, &strsize);
            haveSymtab = true;
            printf("  %s symoff=0x%x nsyms=%u stroff=0x%x strsize=%u\n",
                   macho_cmd_name(cmd), symoff, nsyms, stroff, strsize);
        } else if (cmd == TMACH_LC_DYSYMTAB) {
            if (cmdsize < 80) {
                fprintf(stderr, "tandem objdump: %s: short LC_DYSYMTAB\n", path);
                free(secs);
                return 1;
            }
            uint32_t ilocal, nlocal, iextdef, nextdef, iundef, nundef;
            rd_u32(&f, at + 8, &ilocal);
            rd_u32(&f, at + 12, &nlocal);
            rd_u32(&f, at + 16, &iextdef);
            rd_u32(&f, at + 20, &nextdef);
            rd_u32(&f, at + 24, &iundef);
            rd_u32(&f, at + 28, &nundef);
            printf("  %s ilocalsym=%u nlocalsym=%u iextdefsym=%u nextdefsym=%u iundefsym=%u"
                   " nundefsym=%u\n",
                   macho_cmd_name(cmd), ilocal, nlocal, iextdef, nextdef, iundef, nundef);
        } else if (cmd == TMACH_LC_BUILD_VERSION) {
            if (cmdsize < 24) {
                fprintf(stderr, "tandem objdump: %s: short LC_BUILD_VERSION\n", path);
                free(secs);
                return 1;
            }
            uint32_t platform, minos, sdk, ntools;
            rd_u32(&f, at + 8, &platform);
            rd_u32(&f, at + 12, &minos);
            rd_u32(&f, at + 16, &sdk);
            rd_u32(&f, at + 20, &ntools);
            printf("  %s platform=%s minos=%u.%u sdk=%u.%u ntools=%u\n",
                   macho_cmd_name(cmd), platform == TMACH_PLATFORM_MACOS ? "macOS" : "other",
                   minos >> 16, (minos >> 8) & 0xff, sdk >> 16, (sdk >> 8) & 0xff, ntools);
        } else if (cmd == TMACH_LC_LOAD_DYLINKER) {
            if (cmdsize < 12) {
                fprintf(stderr, "tandem objdump: %s: short LC_LOAD_DYLINKER\n", path);
                free(secs);
                return 1;
            }
            uint32_t stroff_cmd;
            rd_u32(&f, at + 8, &stroff_cmd);
            if (stroff_cmd < 12 || stroff_cmd >= cmdsize) {
                fprintf(stderr, "tandem objdump: %s: bad LC_LOAD_DYLINKER string offset\n",
                        path);
                free(secs);
                return 1;
            }
            const char *dname = (const char *)(buf + at + stroff_cmd);
            printf("  %s name=%.*s\n", macho_cmd_name(cmd), (int)(cmdsize - stroff_cmd), dname);
        } else if (cmd == TMACH_LC_MAIN) {
            if (cmdsize < 24) {
                fprintf(stderr, "tandem objdump: %s: short LC_MAIN\n", path);
                free(secs);
                return 1;
            }
            uint64_t entryoff, stacksize;
            rd_u64(&f, at + 8, &entryoff);
            rd_u64(&f, at + 16, &stacksize);
            printf("  %s entryoff=0x%" PRIx64 " stacksize=0x%" PRIx64 "\n",
                   macho_cmd_name(cmd), entryoff, stacksize);
        } else if (cmd == TMACH_LC_CODE_SIGNATURE) {
            if (cmdsize < 16) {
                fprintf(stderr, "tandem objdump: %s: short LC_CODE_SIGNATURE\n", path);
                free(secs);
                return 1;
            }
            uint32_t dataoff, datasize;
            rd_u32(&f, at + 8, &dataoff);
            rd_u32(&f, at + 12, &datasize);
            printf("  %s dataoff=0x%x datasize=%u\n", macho_cmd_name(cmd), dataoff,
                   datasize);
        } else {
            printf("  %s cmd=0x%x cmdsize=%u\n", macho_cmd_name(cmd), cmd, cmdsize);
        }
        at += cmdsize;
    }

    printf("sections: %d\n", nsec);
    for (int i = 0; i < nsec; i++) {
        const MachViewSec *s = &secs[i];
        printf("  [%d] %s,%s addr=0x%" PRIx64 " size=0x%" PRIx64 " offset=0x%x align=%u"
               " flags=0x%x\n",
               i, s->segname, s->sectname, s->addr, s->size, s->offset, s->align, s->flags);
    }

    if (haveSymtab) {
        if (symoff > len || (uint64_t)nsyms * 16 > len - symoff) {
            fprintf(stderr, "tandem objdump: %s: symbol table runs past the file\n", path);
            free(secs);
            return 1;
        }
        if (stroff > len || strsize > len - stroff) {
            fprintf(stderr, "tandem objdump: %s: string table runs past the file\n", path);
            free(secs);
            return 1;
        }
        const unsigned char *strtab = buf + stroff;
        printf("symbols: %u\n", nsyms);
        for (uint32_t i = 0; i < nsyms; i++) {
            uint64_t sa = (uint64_t)symoff + (uint64_t)i * 16;
            uint32_t n_strx;
            rd_u32(&f, sa, &n_strx);
            uint8_t n_type = buf[sa + 4];
            uint8_t n_sect = buf[sa + 5];
            uint16_t n_desc = 0;
            rd_u16(&f, sa + 6, &n_desc);
            uint64_t n_value;
            rd_u64(&f, sa + 8, &n_value);
            const char *name = n_strx ? str_at(strtab, strsize, n_strx) : NULL;
            const char *tn = macho_sym_type_name(n_type);
            const char *bn = macho_sym_bind_name(n_type, n_desc);
            printf("  [%u] %s type=%s bind=%s sect=%u desc=0x%x value=0x%" PRIx64 "\n", i,
                   name ? name : "<bad-name>", tn, bn, n_sect, n_desc, n_value);
        }
    } else {
        printf("symbols: 0\n");
    }

    uint64_t nrel = 0;
    for (int i = 0; i < nsec; i++) nrel += secs[i].nreloc;
    printf("relocations: %" PRIu64 "\n", nrel);
    for (int i = 0; i < nsec; i++) {
        const MachViewSec *s = &secs[i];
        if (s->nreloc == 0) continue;
        if (s->reloff > len || (uint64_t)s->nreloc * 8 > len - s->reloff) {
            fprintf(stderr, "tandem objdump: %s: relocations of %s,%s run past the file\n", path,
                    s->segname, s->sectname);
            free(secs);
            return 1;
        }
        printf("  section [%d] %s,%s: %u\n", i, s->segname, s->sectname, s->nreloc);
        for (uint32_t j = 0; j < s->nreloc; j++) {
            uint64_t ra = (uint64_t)s->reloff + (uint64_t)j * 8;
            uint32_t w0, w1;
            rd_u32(&f, ra, &w0);
            rd_u32(&f, ra + 4, &w1);
            if (w0 & 0x80000000u) {
                uint32_t addr = w0 & 0xffffffu;
                uint32_t type = (w0 >> 24) & 0xf;
                uint32_t length = (w0 >> 28) & 3;
                uint32_t pcrel = (w0 >> 30) & 1;
                printf("    [%u] addr=0x%x type=%s pcrel=%u length=%u scattered=1 value=0x%x\n",
                       j, addr, macho_reloc_name(type), pcrel, length, w1);
            } else {
                uint32_t symbolnum = w1 & 0xffffffu;
                uint32_t pcrel = (w1 >> 24) & 1;
                uint32_t length = (w1 >> 25) & 3;
                uint32_t ext = (w1 >> 27) & 1;
                uint32_t type = (w1 >> 28) & 0xf;
                if (ext) {
                    const char *name = NULL;
                    if (haveSymtab && symbolnum < nsyms) {
                        uint32_t n_strx;
                        rd_u32(&f, (uint64_t)symoff + (uint64_t)symbolnum * 16, &n_strx);
                        name = n_strx ? str_at(buf + stroff, strsize, n_strx) : NULL;
                    }
                    printf("    [%u] addr=0x%x type=%s pcrel=%u length=%u extern=1 symbol=%u:%s\n",
                           j, w0, macho_reloc_name(type), pcrel, length, symbolnum,
                           name ? name : "<bad-name>");
                } else {
                    printf("    [%u] addr=0x%x type=%s pcrel=%u length=%u extern=0 section=%u\n", j,
                           w0, macho_reloc_name(type), pcrel, length, symbolnum);
                }
            }
        }
    }
    free(secs);
    return 0;
}

int macho_dump(const char *path, const unsigned char *buf, size_t len) {
    return macho_dump_object(path, buf, len);
}

static const char *OBJDUMP_USAGE =
    "Usage: tandem objdump [options] <file.o>...\n"
    "\n"
    "Prints an ELF64 object's header, sections, symbols and relocations.\n"
    "\n"
    "Options\n"
    "  --write-fixture <path>  write the built-in ELF64 fixture object\n"
    "  --write-macho-fixture <path>  write the built-in Mach-O 64 fixture object\n"
    "  -h, --help              show this message\n";

int objdump_command(int argc, char **argv) {
    const char *fixture = NULL;
    const char *macho_fixture_path = NULL;
    const char *files[64];
    int nfiles = 0;
    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            fputs(OBJDUMP_USAGE, stdout);
            return 0;
        }
        if (strcmp(a, "--write-fixture") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "tandem objdump: --write-fixture needs a path\n");
                return 2;
            }
            fixture = argv[++i];
        } else if (strcmp(a, "--write-macho-fixture") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "tandem objdump: --write-macho-fixture needs a path\n");
                return 2;
            }
            macho_fixture_path = argv[++i];
        } else if (a[0] == '-') {
            fprintf(stderr, "tandem objdump: unknown option %s\n\n%s", a, OBJDUMP_USAGE);
            return 2;
        } else if (nfiles < 64) {
            files[nfiles++] = a;
        }
    }
    int status = 0;
    if (macho_fixture_path) {
        MachObject mobj;
        macho_fixture(&mobj);
        char merr[256];
        if (!macho_write(macho_fixture_path, &mobj, merr, sizeof(merr))) {
            fprintf(stderr, "tandem objdump: %s\n", merr);
            status = 1;
        }
    }
    if (fixture) {
        ElfObject obj;
        elf_fixture(&obj);
        char err[256];
        if (!elf_write(fixture, &obj, err, sizeof(err))) {
            fprintf(stderr, "tandem objdump: %s\n", err);
            status = 1;
        }
    }
    for (int i = 0; i < nfiles; i++) {
        unsigned char *buf = NULL;
        size_t len = 0;
        if (!read_file(files[i], &buf, &len)) {
            fprintf(stderr, "tandem objdump: %s: %s\n", files[i], strerror(errno));
            status = 1;
            continue;
        }
        if (dump_object(files[i], buf, len) != 0) status = 1;
        free(buf);
    }
    if (!fixture && !macho_fixture_path && nfiles == 0) {
        fputs(OBJDUMP_USAGE, stderr);
        return 2;
    }
    return status;
}
