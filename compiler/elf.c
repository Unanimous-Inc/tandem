// ELF64 relocatable objects: the writer.
//
// One pass over an ElfObject in memory lays out the file: header, section
// contents aligned to their sh_addralign, then the section header table. The
// symbol table carries a local section symbol per section ahead of the user's
// locals and globals, and the .rela sections name their targets through it, the
// way the GNU assembler does.

#include "elf.h"

static void put_u8(Buf *b, uint8_t v) { buf_char(b, (char)v); }

static void put_u16(Buf *b, uint16_t v) {
    put_u8(b, (uint8_t)(v & 0xff));
    put_u8(b, (uint8_t)((v >> 8) & 0xff));
}

static void put_u32(Buf *b, uint32_t v) {
    put_u16(b, (uint16_t)(v & 0xffff));
    put_u16(b, (uint16_t)(v >> 16));
}

static void put_u64(Buf *b, uint64_t v) {
    put_u32(b, (uint32_t)(v & 0xffffffffu));
    put_u32(b, (uint32_t)(v >> 32));
}

static void put_zeros(Buf *b, size_t n) {
    for (size_t i = 0; i < n; i++) put_u8(b, 0);
}

static bool is_pow2(uint64_t v) { return v && !(v & (v - 1)); }

typedef struct {
    const char *name;
    uint32_t type;
    uint64_t flags;
    uint64_t align;
    uint64_t size;
    uint64_t offset;
    uint32_t link;
    uint32_t info;
    uint64_t entsize;
    const Buf *data;
    bool nobits;
} OutSec;

typedef struct {
    const char *name;
    int user_index; // index in obj->symbols, or -1 for a generated section symbol
    int section;
    uint64_t value;
    uint64_t size;
    uint8_t type;
    uint8_t bind;
    uint8_t visibility;
} SymRow;

static uint64_t reloc_width(uint32_t type) {
    switch (type) {
    case TELF_R_X86_64_NONE: return 0;
    case TELF_R_X86_64_64:
    case TELF_R_X86_64_PC64:
    case TELF_R_X86_64_SIZE64: return 8;
    case TELF_R_X86_64_PC32:
    case TELF_R_X86_64_GOT32:
    case TELF_R_X86_64_PLT32:
    case TELF_R_X86_64_GOTPCREL:
    case TELF_R_X86_64_32:
    case TELF_R_X86_64_32S:
    case TELF_R_X86_64_SIZE32:
    case TELF_R_X86_64_GOTPCRELX:
    case TELF_R_X86_64_REX_GOTPCRELX: return 4;
    case TELF_R_X86_64_16:
    case TELF_R_X86_64_PC16: return 2;
    case TELF_R_X86_64_8:
    case TELF_R_X86_64_PC8: return 1;
    default: return UINT64_MAX;
    }
}

bool elf_write(const char *path, const ElfObject *obj, char *err, size_t errcap) {
#define FAIL(...)                                                             \
    do {                                                                      \
        if (err && errcap) snprintf(err, errcap, __VA_ARGS__);                \
        return false;                                                         \
    } while (0)

    int n_user = obj->sections.len;
    if (n_user <= 0) FAIL("object has no sections");
    if (n_user > 60000) FAIL("too many sections for an ELF64 object (%d)", n_user);

    for (int i = 0; i < n_user; i++) {
        const ElfSection *s = &obj->sections.data[i];
        if (!s->name || !s->name[0]) FAIL("section %d has no name", i);
        uint64_t align = s->align ? s->align : 1;
        if (!is_pow2(align)) FAIL("section %s has alignment %" PRIu64 ", not a power of two",
                                  s->name, align);
        if (s->type == TELF_SHT_NOBITS && s->data.len)
            FAIL("section %s is NOBITS but carries bytes", s->name);
        if (s->type != TELF_SHT_NOBITS && s->size && s->size != s->data.len)
            FAIL("section %s declares size %" PRIu64 " but holds %zu bytes", s->name,
                 s->size, (size_t)s->data.len);
    }

    // Which sections have relocations, and the final section index of each
    // relocation section.
    bool *has_rela = calloc((size_t)n_user, sizeof(bool));
    if (!has_rela) FAIL("out of memory");
    for (int r = 0; r < obj->relocs.len; r++) {
        const ElfReloc *rl = &obj->relocs.data[r];
        if (rl->section < 0 || rl->section >= n_user) {
            free(has_rela);
            FAIL("relocation %d names section %d, out of range", r, rl->section);
        }
        if (!rl->symbol || !rl->symbol[0]) {
            free(has_rela);
            FAIL("relocation %d has no symbol", r);
        }
        uint64_t width = reloc_width(rl->type);
        if (width == UINT64_MAX) {
            free(has_rela);
            FAIL("relocation %d in %s has unsupported type %" PRIu32, r,
                 obj->sections.data[rl->section].name, rl->type);
        }
        const ElfSection *rs = &obj->sections.data[rl->section];
        uint64_t rsize = rs->type == TELF_SHT_NOBITS ? rs->size : (uint64_t)rs->data.len;
        if (rl->offset > rsize || rsize - rl->offset < width) {
            free(has_rela);
            FAIL("relocation %d at offset %" PRIu64 " in %s (%" PRIu64 " bytes) runs past the "
                 "section", r, rl->offset, rs->name, rsize);
        }
        has_rela[rl->section] = true;
    }
    int n_rela = 0;
    for (int i = 0; i < n_user; i++) n_rela += has_rela[i] ? 1 : 0;

    int symtab_idx = 1 + n_user + n_rela;
    int strtab_idx = symtab_idx + 1;
    int shstrtab_idx = strtab_idx + 1;
    int gnustack_idx = shstrtab_idx + 1;
    int total = gnustack_idx + 1;

    // Symbols: null, one section symbol per section, then the user's locals,
    // then the user's globals and weaks.
    int n_user_syms = obj->symbols.len;
    int n_local_user = 0;
    for (int i = 0; i < n_user_syms; i++)
        if (obj->symbols.data[i].bind == TELF_STB_LOCAL) n_local_user++;
    int n_local = 1 + n_user + n_local_user;
    int n_syms = n_local + (n_user_syms - n_local_user);
    if (n_syms > 60000) {
        free(has_rela);
        FAIL("too many symbols for an ELF64 object (%d)", n_syms);
    }

    int *user_sym_idx = calloc((size_t)(n_user_syms ? n_user_syms : 1), sizeof(int));
    if (!user_sym_idx) {
        free(has_rela);
        FAIL("out of memory");
    }
    int next_local = 1 + n_user;
    int next_global = n_local;
    for (int i = 0; i < n_user_syms; i++) {
        const ElfSymbol *sym = &obj->symbols.data[i];
        if (!sym->name || !sym->name[0]) {
            free(has_rela);
            free(user_sym_idx);
            FAIL("symbol %d has no name", i);
        }
        if (sym->bind > TELF_STB_WEAK) {
            free(has_rela);
            free(user_sym_idx);
            FAIL("symbol %s has binding %u", sym->name, sym->bind);
        }
        if (sym->type > TELF_STT_FILE) {
            free(has_rela);
            free(user_sym_idx);
            FAIL("symbol %s has type %u", sym->name, sym->type);
        }
        if (sym->section < 0 && sym->section != TELF_SHN_UNDEF &&
            sym->section != TELF_SHN_ABS) {
            free(has_rela);
            free(user_sym_idx);
            FAIL("symbol %s names section %d, out of range", sym->name, sym->section);
        }
        if (sym->section >= n_user) {
            free(has_rela);
            free(user_sym_idx);
            FAIL("symbol %s names section %d, out of range", sym->name, sym->section);
        }
        if (sym->section >= 0) {
            const ElfSection *sec = &obj->sections.data[sym->section];
            uint64_t secsize = sec->type == TELF_SHT_NOBITS ? sec->size : (uint64_t)sec->data.len;
            if (sym->value > secsize || secsize - sym->value < sym->size) {
                free(has_rela);
                free(user_sym_idx);
                FAIL("symbol %s (value %" PRIu64 ", size %" PRIu64 ") runs past section %s "
                     "(%" PRIu64 " bytes)", sym->name, sym->value, sym->size, sec->name,
                     secsize);
            }
        }
        if (sym->visibility > TELF_STV_PROTECTED) {
            free(has_rela);
            free(user_sym_idx);
            FAIL("symbol %s has visibility %u", sym->name, sym->visibility);
        }
        user_sym_idx[i] = sym->bind == TELF_STB_LOCAL ? next_local++ : next_global++;
    }

    // Name lookup for relocation targets. User symbols win over a section with
    // the same name, the same way a reference resolves to a label before a
    // section.
    StrMap by_name;
    strmap_init(&by_name);
    for (int i = 0; i < n_user_syms; i++) {
        const char *name = obj->symbols.data[i].name;
        if (strmap_get(&by_name, name) >= 0) {
            free(has_rela);
            free(user_sym_idx);
            FAIL("duplicate symbol %s", name);
        }
        strmap_put(&by_name, name, user_sym_idx[i]);
    }
    for (int i = 0; i < n_user; i++) {
        const char *name = obj->sections.data[i].name;
        if (strmap_get(&by_name, name) < 0) strmap_put(&by_name, name, 1 + i);
    }

    // The symbol table and its strings.
    Buf strtab, symtab;
    buf_init(&strtab);
    buf_init(&symtab);
    put_u8(&strtab, 0);
    put_zeros(&symtab, 24); // symbol 0
    SymRow *rows = calloc((size_t)n_syms, sizeof(SymRow));
    if (!rows) {
        free(has_rela);
        free(user_sym_idx);
        FAIL("out of memory");
    }
    int row = 0;
    rows[row].name = "";
    rows[row].user_index = -1;
    rows[row].section = TELF_SHN_UNDEF;
    rows[row].type = TELF_STT_NOTYPE;
    rows[row].bind = TELF_STB_LOCAL;
    row++;
    for (int i = 0; i < n_user; i++) {
        rows[row].name = obj->sections.data[i].name;
        rows[row].user_index = -1;
        rows[row].section = i;
        rows[row].type = TELF_STT_SECTION;
        rows[row].bind = TELF_STB_LOCAL;
        row++;
    }
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < n_user_syms; i++) {
            const ElfSymbol *sym = &obj->symbols.data[i];
            bool local = sym->bind == TELF_STB_LOCAL;
            if ((pass == 0) != local) continue;
            rows[row].name = sym->name;
            rows[row].user_index = i;
            rows[row].section = sym->section;
            rows[row].value = sym->value;
            rows[row].size = sym->size;
            rows[row].type = sym->type;
            rows[row].bind = sym->bind;
            rows[row].visibility = sym->visibility;
            row++;
        }
    }
    for (int i = 1; i < n_syms; i++) {
        const SymRow *r = &rows[i];
        uint32_t off = 0;
        if (r->name && r->name[0]) {
            off = (uint32_t)strtab.len;
            buf_str(&strtab, r->name);
            put_u8(&strtab, 0);
        }
        uint16_t shndx;
        if (r->user_index < 0 && i == 0) shndx = 0;
        else if (r->section == TELF_SHN_UNDEF) shndx = 0;
        else if (r->section == TELF_SHN_ABS) shndx = 0xfff1;
        else shndx = (uint16_t)(r->section + 1);
        // A section symbol's st_name is conventionally zero.
        uint32_t name_at = r->type == TELF_STT_SECTION ? 0 : off;
        put_u32(&symtab, name_at);
        put_u8(&symtab, (uint8_t)((r->bind << 4) | (r->type & 0xf)));
        put_u8(&symtab, r->visibility);
        put_u16(&symtab, shndx);
        put_u64(&symtab, r->value);
        put_u64(&symtab, r->size);
    }
    // Relocation sections, one per section that has relocations.
    Buf *rela_data = calloc((size_t)(n_user ? n_user : 1), sizeof(Buf));
    if (!rela_data) {
        free(has_rela);
        free(user_sym_idx);
        FAIL("out of memory");
    }
    for (int i = 0; i < n_user; i++)
        if (has_rela[i]) buf_init(&rela_data[i]);
    for (int r = 0; r < obj->relocs.len; r++) {
        const ElfReloc *rl = &obj->relocs.data[r];
        int sidx = strmap_get(&by_name, rl->symbol);
        if (sidx < 0) {
            free(has_rela);
            free(user_sym_idx);
            FAIL("relocation in %s at offset %" PRIu64 " names unknown symbol %s",
                 obj->sections.data[rl->section].name, rl->offset, rl->symbol);
        }
        Buf *b = &rela_data[rl->section];
        put_u64(b, rl->offset);
        put_u64(b, ((uint64_t)(uint32_t)sidx << 32) | (uint64_t)rl->type);
        put_u64(b, (uint64_t)rl->addend);
    }

    // Section headers.
    OutSec *out = calloc((size_t)total, sizeof(OutSec));
    if (!out) {
        free(has_rela);
        free(user_sym_idx);
        FAIL("out of memory");
    }
    out[0].name = "";
    for (int i = 0; i < n_user; i++) {
        const ElfSection *s = &obj->sections.data[i];
        OutSec *o = &out[1 + i];
        o->name = s->name;
        o->type = s->type;
        o->flags = s->flags;
        o->align = s->align ? s->align : 1;
        o->nobits = s->type == TELF_SHT_NOBITS;
        o->size = o->nobits ? s->size : (uint64_t)s->data.len;
        o->data = o->nobits ? NULL : &s->data;
    }
    int pos = 1 + n_user;
    for (int i = 0; i < n_user; i++) {
        if (!has_rela[i]) continue;
        OutSec *o = &out[pos];
        o->name = str_fmt(".rela%s", obj->sections.data[i].name[0] == '.'
                                       ? obj->sections.data[i].name
                                       : str_fmt(".%s", obj->sections.data[i].name));
        o->type = TELF_SHT_RELA;
        o->align = 8;
        o->size = (uint64_t)rela_data[i].len;
        o->data = &rela_data[i];
        o->link = (uint32_t)symtab_idx;
        o->info = (uint32_t)(1 + i);
        o->entsize = 24;
        pos++;
    }
    out[symtab_idx].name = ".symtab";
    out[symtab_idx].type = TELF_SHT_SYMTAB;
    out[symtab_idx].align = 8;
    out[symtab_idx].size = (uint64_t)symtab.len;
    out[symtab_idx].data = &symtab;
    out[symtab_idx].link = (uint32_t)strtab_idx;
    out[symtab_idx].info = (uint32_t)n_local;
    out[symtab_idx].entsize = 24;

    out[strtab_idx].name = ".strtab";
    out[strtab_idx].type = TELF_SHT_STRTAB;
    out[strtab_idx].align = 1;
    out[strtab_idx].size = (uint64_t)strtab.len;
    out[strtab_idx].data = &strtab;

    Buf shstrtab;
    buf_init(&shstrtab);
    put_u8(&shstrtab, 0);
    uint32_t *sh_name = calloc((size_t)total, sizeof(uint32_t));
    if (!sh_name) {
        free(has_rela);
        free(user_sym_idx);
        FAIL("out of memory");
    }
    out[shstrtab_idx].name = ".shstrtab";
    out[shstrtab_idx].type = TELF_SHT_STRTAB;
    out[shstrtab_idx].align = 1;
    out[gnustack_idx].name = ".note.GNU-stack";
    out[gnustack_idx].type = TELF_SHT_PROGBITS;
    out[gnustack_idx].align = 1;
    out[gnustack_idx].flags = 0; // non-executable stack
    for (int i = 1; i < total; i++) {
        sh_name[i] = (uint32_t)shstrtab.len;
        buf_str(&shstrtab, out[i].name);
        put_u8(&shstrtab, 0);
    }
    out[shstrtab_idx].size = (uint64_t)shstrtab.len;
    out[shstrtab_idx].data = &shstrtab;

    // File offsets.
    uint64_t off = 64;
    for (int i = 1; i < total; i++) {
        uint64_t a = out[i].align ? out[i].align : 1;
        off = (off + a - 1) / a * a;
        out[i].offset = off;
        if (!out[i].nobits) off += out[i].size;
    }
    uint64_t shoff = (off + 7) / 8 * 8;

    // The file.
    Buf file;
    buf_init(&file);
    put_u8(&file, 0x7f);
    buf_char(&file, 'E');
    buf_char(&file, 'L');
    buf_char(&file, 'F');
    put_u8(&file, 2); // ELFCLASS64
    put_u8(&file, 1); // ELFDATA2LSB
    put_u8(&file, 1); // EV_CURRENT
    put_u8(&file, 0); // ELFOSABI_SYSV
    put_zeros(&file, 8);
    put_u16(&file, TELF_ET_REL);
    put_u16(&file, obj->machine ? obj->machine : TELF_EM_X86_64);
    put_u32(&file, 1);
    put_u64(&file, 0); // e_entry
    put_u64(&file, 0); // e_phoff
    put_u64(&file, shoff);
    put_u32(&file, 0); // e_flags
    put_u16(&file, 64); // e_ehsize
    put_u16(&file, 0); // e_phentsize
    put_u16(&file, 0); // e_phnum
    put_u16(&file, 64); // e_shentsize
    put_u16(&file, (uint16_t)total);
    put_u16(&file, (uint16_t)shstrtab_idx);

    for (int i = 1; i < total; i++) {
        while ((uint64_t)file.len < out[i].offset) put_u8(&file, 0);
        if (!out[i].nobits && out[i].data && out[i].data->len)
            buf_add(&file, out[i].data->data, (size_t)out[i].data->len);
    }
    while ((uint64_t)file.len < shoff) put_u8(&file, 0);

    put_zeros(&file, 64); // section 0
    for (int i = 1; i < total; i++) {
        put_u32(&file, sh_name[i]);
        put_u32(&file, out[i].type);
        put_u64(&file, out[i].flags);
        put_u64(&file, 0); // sh_addr
        put_u64(&file, out[i].offset);
        put_u64(&file, out[i].size);
        put_u32(&file, out[i].link);
        put_u32(&file, out[i].info);
        put_u64(&file, out[i].align ? out[i].align : 1);
        put_u64(&file, out[i].entsize);
    }

    FILE *f = fopen(path, "wb");
    if (!f) {
        free(has_rela);
        free(user_sym_idx);
        FAIL("cannot write %s: %s", path, strerror(errno));
    }
    bool wrote = fwrite(file.data, 1, file.len, f) == file.len;
    int close_status = fclose(f);
    if (!wrote || close_status != 0) {
        free(has_rela);
        free(user_sym_idx);
        FAIL("cannot write %s: %s", path, strerror(errno));
    }
    free(has_rela);
    free(user_sym_idx);
    return true;
#undef FAIL
}

// The fixture object. .text:
//
//   0: e8 00 00 00 00        call fixture_helper
//   5: b8 3c 00 00 00        mov $60, %eax
//  10: 31 ff                 xor %edi, %edi
//  12: 0f 05                 syscall
//  14: b8 01 00 00 00        mov $1, %eax          (fixture_helper)
//  19: bf 01 00 00 00        mov $1, %edi
//  24: 48 8d 35 00 00 00 00  lea msg(%rip), %rsi
//  31: ba 0b 00 00 00        mov $11, %edx
//  36: 0f 05                 syscall
//  38: c3                    ret
static void fixture_bytes(Buf *text, Buf *rodata, Buf *data) {
    buf_init(text);
    buf_init(rodata);
    buf_init(data);
    static const unsigned char code[] = {
        0xe8, 0x00, 0x00, 0x00, 0x00,       // call fixture_helper
        0xb8, 0x3c, 0x00, 0x00, 0x00,       // mov $60, %eax
        0x31, 0xff,                         // xor %edi, %edi
        0x0f, 0x05,                         // syscall
        0xb8, 0x01, 0x00, 0x00, 0x00,       // mov $1, %eax
        0xbf, 0x01, 0x00, 0x00, 0x00,       // mov $1, %edi
        0x48, 0x8d, 0x35, 0x00, 0x00, 0x00, 0x00, // lea msg(%rip), %rsi
        0xba, 0x0b, 0x00, 0x00, 0x00,       // mov $11, %edx
        0x0f, 0x05,                         // syscall
        0xc3,                               // ret
    };
    buf_add(text, (const char *)code, sizeof(code));
    buf_str(rodata, "own object\n");
    for (int i = 0; i < 8; i++) buf_char(data, 0);
}

void elf_fixture(ElfObject *obj) {
    memset(obj, 0, sizeof(*obj));
    Buf text, rodata, data;
    fixture_bytes(&text, &rodata, &data);

    ElfSection s;
    memset(&s, 0, sizeof(s));
    s.name = ".text";
    s.type = TELF_SHT_PROGBITS;
    s.flags = TELF_SHF_ALLOC | TELF_SHF_EXECINSTR;
    s.align = 16;
    s.data = text;
    vec_push(obj->sections, s);

    memset(&s, 0, sizeof(s));
    s.name = ".rodata";
    s.type = TELF_SHT_PROGBITS;
    s.flags = TELF_SHF_ALLOC;
    s.align = 8;
    s.data = rodata;
    vec_push(obj->sections, s);

    memset(&s, 0, sizeof(s));
    s.name = ".data";
    s.type = TELF_SHT_PROGBITS;
    s.flags = TELF_SHF_ALLOC | TELF_SHF_WRITE;
    s.align = 8;
    s.data = data;
    vec_push(obj->sections, s);

    memset(&s, 0, sizeof(s));
    s.name = ".bss";
    s.type = TELF_SHT_NOBITS;
    s.flags = TELF_SHF_ALLOC | TELF_SHF_WRITE;
    s.align = 8;
    s.size = 16;
    buf_init(&s.data);
    vec_push(obj->sections, s);

    ElfSymbol y;
    memset(&y, 0, sizeof(y));
    y.name = "fixture_entry";
    y.section = 0;
    y.value = 0;
    y.size = 14;
    y.type = TELF_STT_FUNC;
    y.bind = TELF_STB_GLOBAL;
    vec_push(obj->symbols, y);

    memset(&y, 0, sizeof(y));
    y.name = "fixture_helper";
    y.section = 0;
    y.value = 14;
    y.size = 25;
    y.type = TELF_STT_FUNC;
    y.bind = TELF_STB_LOCAL;
    vec_push(obj->symbols, y);

    memset(&y, 0, sizeof(y));
    y.name = "msg";
    y.section = 1;
    y.value = 0;
    y.size = 11;
    y.type = TELF_STT_OBJECT;
    y.bind = TELF_STB_LOCAL;
    vec_push(obj->symbols, y);

    memset(&y, 0, sizeof(y));
    y.name = "fixture_pointer";
    y.section = 2;
    y.value = 0;
    y.size = 8;
    y.type = TELF_STT_OBJECT;
    y.bind = TELF_STB_GLOBAL;
    vec_push(obj->symbols, y);

    memset(&y, 0, sizeof(y));
    y.name = "fixture_scratch";
    y.section = 3;
    y.value = 0;
    y.size = 16;
    y.type = TELF_STT_OBJECT;
    y.bind = TELF_STB_GLOBAL;
    vec_push(obj->symbols, y);

    memset(&y, 0, sizeof(y));
    y.name = "fixture_external";
    y.section = TELF_SHN_UNDEF;
    y.type = TELF_STT_FUNC;
    y.bind = TELF_STB_GLOBAL;
    vec_push(obj->symbols, y);

    ElfReloc r;
    memset(&r, 0, sizeof(r));
    r.section = 0;
    r.offset = 1;
    r.symbol = "fixture_helper";
    r.type = TELF_R_X86_64_PLT32;
    r.addend = -4;
    vec_push(obj->relocs, r);

    memset(&r, 0, sizeof(r));
    r.section = 0;
    r.offset = 27;
    r.symbol = "msg";
    r.type = TELF_R_X86_64_PC32;
    r.addend = -4;
    vec_push(obj->relocs, r);

    memset(&r, 0, sizeof(r));
    r.section = 2;
    r.offset = 0;
    r.symbol = "msg";
    r.type = TELF_R_X86_64_64;
    r.addend = 0;
    vec_push(obj->relocs, r);
}
