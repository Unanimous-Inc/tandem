// 64-bit Mach-O relocatable objects: the writer.
//
// One pass over a MachObject lays out the file: mach_header_64, one
// LC_SEGMENT_64 per distinct segment (each carrying its section_64 entries),
// LC_SYMTAB and LC_BUILD_VERSION, then the section data aligned to each
// section's alignment, the nlist_64 table and the string table. The layout is
// the one ld64.lld expects of an arm64 MH_OBJECT, without depending on the
// arm64 encoder: any section and symbol set goes in.

#include "macho.h"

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

// A fixed-width 16-byte Mach-O name field, NUL-padded.
static void put_name16(Buf *b, const char *name) {
    size_t n = strlen(name);
    buf_add(b, name, n);
    put_zeros(b, 16 - n);
}

static bool is_pow2(uint64_t v) { return v && !(v & (v - 1)); }

static uint32_t align_exp(uint64_t a) {
    uint32_t e = 0;
    while ((a >> e) > 1) e++;
    return e;
}

static uint64_t align_up(uint64_t v, uint64_t a) {
    if (a < 1) a = 1;
    return (v + a - 1) / a * a;
}

typedef struct {
    const char *name;
    int nsects;
    uint64_t vmsize;
    uint64_t filesize;
    uint64_t fileoff;
    uint64_t addr_base;
} Seg;

typedef struct {
    int user;      // index into obj->sections
    int seg;       // index into segs
    uint64_t addr; // address inside its segment
    uint64_t offset; // file offset
} OutSec;

typedef struct {
    int user;
    const char *name;
    int section;
    uint64_t value, size;
    uint8_t bind;
    int row;       // nlist index
} SymRow;

bool macho_write(const char *path, const MachObject *obj, char *err, size_t errcap) {
#define FAIL(...)                                                    \
    do {                                                             \
        snprintf(err, errcap, __VA_ARGS__);                          \
        goto fail;                                                   \
    } while (0)
    int nsec = obj->sections.len;
    int nsym = obj->symbols.len;

    Seg *segs = calloc((size_t)(nsec ? nsec : 1), sizeof(Seg));
    OutSec *out = calloc((size_t)(nsec ? nsec : 1), sizeof(OutSec));
    SymRow *rows = calloc((size_t)(nsym ? nsym : 1), sizeof(SymRow));
    int *symidx = calloc((size_t)(nsym ? nsym : 1), sizeof(int));
    Buf symtab, strtab, cmds, relbuf;
    buf_init(&symtab);
    buf_init(&strtab);
    buf_init(&cmds);
    buf_init(&relbuf);
    uint32_t *name_off = NULL;
    uint32_t *reloff = NULL;
    uint32_t *nreloc = NULL;
    MachReloc *rr = NULL;
    if (!segs || !out || !rows || !symidx) FAIL("out of memory");

    // Validate sections and group them into segments in first-seen order.
    int nseg = 0;
    for (int i = 0; i < nsec; i++) {
        const MachSection *s = &obj->sections.data[i];
        if (!s->segname || !s->segname[0]) FAIL("section %d has no segment name", i);
        if (!s->sectname || !s->sectname[0]) FAIL("section %d has no name", i);
        if (strlen(s->segname) > 15) FAIL("segment name %s is longer than 15 bytes", s->segname);
        if (strlen(s->sectname) > 15)
            FAIL("section name %s is longer than 15 bytes", s->sectname);
        uint64_t a = s->align ? s->align : 1;
        if (!is_pow2(a)) FAIL("section %s alignment %" PRIu64 " is not a power of two",
                              s->sectname, a);
        int seg = -1;
        for (int k = 0; k < nseg; k++)
            if (strcmp(segs[k].name, s->segname) == 0) seg = k;
        if (seg < 0) {
            seg = nseg++;
            segs[seg].name = s->segname;
        }
        segs[seg].nsects++;
        out[i].user = i;
        out[i].seg = seg;
    }

    // Validate symbols: names, sections, ranges, no duplicates.
    StrMap seen;
    strmap_init(&seen);
    for (int i = 0; i < nsym; i++) {
        const MachSymbol *y = &obj->symbols.data[i];
        if (!y->name || !y->name[0]) FAIL("symbol %d has no name", i);
        if (y->bind > TMACH_BIND_WEAK) FAIL("symbol %s has binding %u", y->name, y->bind);
        if (strmap_get(&seen, y->name) >= 0) FAIL("duplicate symbol %s", y->name);
        strmap_put(&seen, y->name, i);
        if (y->section < -1 || y->section >= nsec)
            FAIL("symbol %s names section %d, out of range", y->name, y->section);
        if (y->section >= 0) {
            const MachSection *s = &obj->sections.data[y->section];
            uint64_t secsize = (s->flags & 0xff) == TMACH_S_ZEROFILL ? s->size
                                                                     : (uint64_t)s->data.len;
            if (y->value > secsize || secsize - y->value < y->size)
                FAIL("symbol %s (value %" PRIu64 ", size %" PRIu64
                     ") runs past section %s (%" PRIu64 " bytes)",
                     y->name, y->value, y->size, s->sectname, secsize);
        }
    }

    // Locals first, then globals and weaks: the order Mach-O tools expect.
    int row = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < nsym; i++) {
            const MachSymbol *y = &obj->symbols.data[i];
            bool local = y->bind == TMACH_BIND_LOCAL;
            if ((pass == 0) != local) continue;
            rows[row].user = i;
            rows[row].name = y->name;
            rows[row].section = y->section;
            rows[row].value = y->section >= 0 ? y->value : 0;
            rows[row].size = y->section >= 0 ? y->size : 0;
            rows[row].bind = y->bind;
            rows[row].row = row;
            symidx[i] = row;
            row++;
        }
    }
    uint32_t nlocal = 0, nextdef = 0, nundef = 0;
    for (int i = 0; i < nsym; i++) {
        const MachSymbol *y = &obj->symbols.data[rows[i].user];
        if (y->bind == TMACH_BIND_LOCAL) nlocal++;
        else if (y->section >= 0) nextdef++;
        else nundef++;
    }

    // Load command sizes: one segment command per segment, then SYMTAB,
    // BUILD_VERSION and DYSYMTAB.
    size_t sizeofcmds = 0;
    for (int k = 0; k < nseg; k++) sizeofcmds += 72 + 80 * (size_t)segs[k].nsects;
    sizeofcmds += 24 + 24 + 80;
    if (sizeofcmds > 0xffffffffu) FAIL("load commands are too large");

    // The string table: a leading NUL so no symbol has offset 0.
    put_u8(&strtab, 0);
    name_off = calloc((size_t)(nsym ? nsym : 1), sizeof(uint32_t));
    if (!name_off) FAIL("out of memory");
    for (int i = 0; i < nsym; i++) {
        const MachSymbol *y = &obj->symbols.data[i];
        name_off[i] = (uint32_t)strtab.len;
        buf_str(&strtab, y->name);
        put_u8(&strtab, 0);
    }

    // Section addresses and file offsets.
    uint64_t off = align_up(32 + sizeofcmds, 16);
    for (int k = 0; k < nseg; k++) {
        uint64_t addr = 0;
        segs[k].addr_base = 0;
        segs[k].fileoff = off;
        for (int i = 0; i < nsec; i++) {
            if (out[i].seg != k) continue;
            const MachSection *s = &obj->sections.data[i];
            uint64_t a = s->align ? s->align : 1;
            addr = align_up(addr, a);
            out[i].addr = addr;
            bool zerofill = (s->flags & 0xff) == TMACH_S_ZEROFILL;
            uint64_t size = zerofill ? s->size : (uint64_t)s->data.len;
            addr += size;
            if (!zerofill) {
                off = align_up(off, a);
                out[i].offset = off;
                off += size;
                segs[k].filesize += size;
            } else {
                out[i].offset = off;
            }
        }
        segs[k].vmsize = addr;
        if (segs[k].nsects == 0) segs[k].fileoff = 0;
    }

    // Relocations: each section's entries are sorted by address (stable, so a
    // subtractor stays before the unsigned entry it pairs with) and laid out
    // after the section data, before the symbol table.
    reloff = calloc((size_t)(nsec ? nsec : 1), sizeof(uint32_t));
    nreloc = calloc((size_t)(nsec ? nsec : 1), sizeof(uint32_t));
    int maxrel = 0;
    for (int i = 0; i < nsec; i++)
        if (obj->sections.data[i].relocs.len > maxrel) maxrel = obj->sections.data[i].relocs.len;
    rr = calloc((size_t)(maxrel ? maxrel : 1), sizeof *rr);
    if (!reloff || !nreloc || !rr) FAIL("out of memory");
    uint64_t relstart = align_up(off, 8);
    off = relstart;
    for (int i = 0; i < nsec; i++) {
        const MachSection *s = &obj->sections.data[i];
        int nr = s->relocs.len;
        if (nr == 0) continue;
        memcpy(rr, s->relocs.data, (size_t)nr * sizeof *rr);
        for (int a = 1; a < nr; a++) {
            MachReloc key = rr[a];
            int b = a - 1;
            while (b >= 0 && rr[b].offset > key.offset) {
                rr[b + 1] = rr[b];
                b--;
            }
            rr[b + 1] = key;
        }
        uint64_t secsize =
            (s->flags & 0xff) == TMACH_S_ZEROFILL ? s->size : (uint64_t)s->data.len;
        for (int j = 0; j < nr; j++) {
            const MachReloc *r = &rr[j];
            if (r->type > TMACH_RELOC_PAGEOFF12)
                FAIL("relocation in section %s has unknown type %u", s->sectname, r->type);
            if (r->length > 3)
                FAIL("relocation at offset %" PRIu64 " in section %s has length %u",
                     r->offset, s->sectname, r->length);
            uint64_t width = (uint64_t)1 << r->length;
            if (r->offset > 0xffffffffu || r->offset % width != 0 || r->offset > secsize ||
                secsize - r->offset < width)
                FAIL("relocation at offset %" PRIu64 " in section %s is outside its %" PRIu64
                     "-byte field",
                     r->offset, s->sectname, width);
            switch (r->type) {
            case TMACH_RELOC_BRANCH26:
            case TMACH_RELOC_PAGE21:
                if (!r->pcrel || r->length != 2)
                    FAIL("relocation %u at offset %" PRIu64 " in section %s must be a 4-byte "
                         "PC-relative field",
                         r->type, r->offset, s->sectname);
                break;
            case TMACH_RELOC_PAGEOFF12:
                if (r->pcrel || r->length != 2)
                    FAIL("PAGEOFF12 at offset %" PRIu64 " in section %s must be a 4-byte "
                         "non-PC-relative field",
                         r->offset, s->sectname);
                break;
            case TMACH_RELOC_UNSIGNED:
                if (r->pcrel || (r->length != 2 && r->length != 3))
                    FAIL("UNSIGNED at offset %" PRIu64 " in section %s must be a 4- or 8-byte "
                         "absolute field",
                         r->offset, s->sectname);
                break;
            case TMACH_RELOC_SUBTRACTOR:
                if (r->pcrel || (r->length != 2 && r->length != 3))
                    FAIL("SUBTRACTOR at offset %" PRIu64 " in section %s must be a 4- or 8-byte "
                         "absolute field",
                         r->offset, s->sectname);
                if (j + 1 >= nr || rr[j + 1].type != TMACH_RELOC_UNSIGNED ||
                    rr[j + 1].offset != r->offset)
                    FAIL("SUBTRACTOR at offset %" PRIu64 " in section %s is not followed by an "
                         "UNSIGNED entry at the same address",
                         r->offset, s->sectname);
                if (rr[j + 1].length != r->length || rr[j + 1].pcrel)
                    FAIL("SUBTRACTOR at offset %" PRIu64 " in section %s pairs with an UNSIGNED "
                         "of a different width",
                         r->offset, s->sectname);
                break;
            }
            if (r->scattered) {
                if (r->symbol >= 0)
                    FAIL("scattered relocation in section %s names a symbol", s->sectname);
                if (r->offset > 0xffffffu)
                    FAIL("scattered relocation offset %" PRIu64 " in section %s exceeds 24 bits",
                         r->offset, s->sectname);
                if (r->value > 0xffffffffu)
                    FAIL("scattered relocation value 0x%" PRIx64 " in section %s exceeds 32 bits",
                         r->value, s->sectname);
                put_u32(&relbuf, (uint32_t)r->offset | (r->type << 24) |
                                     ((uint32_t)r->length << 28) |
                                     ((uint32_t)(r->pcrel ? 1 : 0) << 30) | (1u << 31));
                put_u32(&relbuf, (uint32_t)r->value);
            } else {
                uint32_t symnum, ext;
                if (r->symbol >= 0) {
                    if (r->symbol >= nsym)
                        FAIL("relocation in section %s names symbol %d, out of range",
                             s->sectname, r->symbol);
                    symnum = (uint32_t)symidx[r->symbol];
                    ext = 1;
                } else {
                    if (r->target_section < 1 || r->target_section > (uint32_t)nsec)
                        FAIL("relocation in section %s names section %u, out of range",
                             s->sectname, r->target_section);
                    symnum = r->target_section;
                    ext = 0;
                }
                put_u32(&relbuf, (uint32_t)r->offset);
                put_u32(&relbuf, symnum | ((uint32_t)(r->pcrel ? 1 : 0) << 24) |
                                      ((uint32_t)r->length << 25) | (ext << 27) |
                                      (r->type << 28));
            }
        }
        reloff[i] = (uint32_t)off;
        nreloc[i] = (uint32_t)nr;
        off += (uint64_t)nr * 8;
    }

    // Symbol table and string table after the relocation entries.
    uint64_t symoff = align_up(off, 8);
    for (int i = 0; i < nsym; i++) {
        const MachSymbol *y = &obj->symbols.data[i];
        uint8_t n_type, n_desc = 0;
        if (y->section >= 0) {
            n_type = (uint8_t)(TMACH_N_SECT | (y->bind == TMACH_BIND_LOCAL ? 0 : TMACH_N_EXT));
            if (y->bind == TMACH_BIND_WEAK) n_desc = TMACH_N_WEAK_DEF;
        } else {
            n_type = (uint8_t)(TMACH_N_UNDF | (y->bind == TMACH_BIND_LOCAL ? 0 : TMACH_N_EXT));
            if (y->bind == TMACH_BIND_WEAK) n_desc = TMACH_N_WEAK_REF;
        }
        put_u32(&symtab, name_off[i]);
        put_u8(&symtab, n_type);
        put_u8(&symtab, (uint8_t)(y->section >= 0 ? y->section + 1 : 0));
        put_u16(&symtab, n_desc);
        put_u64(&symtab, y->section >= 0 ? y->value : 0);
    }
    uint64_t stroff = symoff + (uint64_t)symtab.len;

    // The load commands.
    for (int k = 0; k < nseg; k++) {
        put_u32(&cmds, TMACH_LC_SEGMENT_64);
        put_u32(&cmds, (uint32_t)(72 + 80 * (size_t)segs[k].nsects));
        put_name16(&cmds, segs[k].name);
        put_u64(&cmds, 0); // vmaddr
        put_u64(&cmds, segs[k].vmsize);
        put_u64(&cmds, segs[k].nsects ? segs[k].fileoff : 0);
        put_u64(&cmds, segs[k].filesize);
        put_u32(&cmds, 7); // maxprot
        put_u32(&cmds, strcmp(segs[k].name, "__TEXT") == 0 ? 5 : 3); // initprot
        put_u32(&cmds, (uint32_t)segs[k].nsects);
        put_u32(&cmds, 0); // flags
        for (int i = 0; i < nsec; i++) {
            if (out[i].seg != k) continue;
            const MachSection *s = &obj->sections.data[i];
            bool zerofill = (s->flags & 0xff) == TMACH_S_ZEROFILL;
            put_name16(&cmds, s->sectname);
            put_name16(&cmds, s->segname);
            put_u64(&cmds, out[i].addr);
            put_u64(&cmds, zerofill ? s->size : (uint64_t)s->data.len);
            put_u32(&cmds, (uint32_t)out[i].offset);
            put_u32(&cmds, align_exp(s->align ? s->align : 1));
            put_u32(&cmds, reloff[i]);
            put_u32(&cmds, nreloc[i]);
            put_u32(&cmds, s->flags);
            put_u32(&cmds, 0); // reserved1
            put_u32(&cmds, 0); // reserved2
            put_u32(&cmds, 0); // reserved3
        }
    }
    put_u32(&cmds, TMACH_LC_SYMTAB);
    put_u32(&cmds, 24);
    put_u32(&cmds, (uint32_t)symoff);
    put_u32(&cmds, (uint32_t)nsym);
    put_u32(&cmds, (uint32_t)stroff);
    put_u32(&cmds, (uint32_t)strtab.len);
    put_u32(&cmds, TMACH_LC_BUILD_VERSION);
    put_u32(&cmds, 24);
    put_u32(&cmds, obj->platform ? obj->platform : TMACH_PLATFORM_MACOS);
    put_u32(&cmds, obj->minos ? obj->minos : (14u << 16));
    put_u32(&cmds, obj->sdk ? obj->sdk : (14u << 16));
    put_u32(&cmds, 0); // ntools
    put_u32(&cmds, TMACH_LC_DYSYMTAB);
    put_u32(&cmds, 80);
    put_u32(&cmds, 0); // ilocalsym
    put_u32(&cmds, nlocal);
    put_u32(&cmds, nlocal); // iextdefsym
    put_u32(&cmds, nextdef);
    put_u32(&cmds, nlocal + nextdef); // iundefsym
    put_u32(&cmds, nundef);
    for (int i = 0; i < 12; i++) put_u32(&cmds, 0); // table offsets and counts

    // The file.
    Buf file;
    buf_init(&file);
    put_u32(&file, TMACH_MAGIC_64);
    put_u32(&file, TMACH_CPU_TYPE_ARM64);
    put_u32(&file, TMACH_CPU_SUBTYPE_ARM64_ALL);
    put_u32(&file, TMACH_MH_OBJECT);
    put_u32(&file, (uint32_t)(nseg + 3));
    put_u32(&file, (uint32_t)sizeofcmds);
    put_u32(&file, 0); // flags
    put_u32(&file, 0); // reserved
    buf_add(&file, cmds.data, cmds.len);
    for (int i = 0; i < nsec; i++) {
        const MachSection *s = &obj->sections.data[i];
        if ((s->flags & 0xff) == TMACH_S_ZEROFILL) continue;
        while ((uint64_t)file.len < out[i].offset) put_u8(&file, 0);
        if (s->data.len) buf_add(&file, s->data.data, s->data.len);
    }
    if (relbuf.len) {
        while ((uint64_t)file.len < relstart) put_u8(&file, 0);
        buf_add(&file, relbuf.data, relbuf.len);
    }
    while ((uint64_t)file.len < symoff) put_u8(&file, 0);
    if (symtab.len) buf_add(&file, symtab.data, symtab.len);
    buf_add(&file, strtab.data, strtab.len);

    FILE *f = fopen(path, "wb");
    if (!f) FAIL("cannot write %s: %s", path, strerror(errno));
    bool wrote = fwrite(file.data, 1, file.len, f) == file.len;
    int closed = fclose(f);
    if (!wrote || closed != 0) FAIL("cannot write %s: %s", path, strerror(errno));

    free(segs);
    free(out);
    free(rows);
    free(symidx);
    free(name_off);
    free(reloff);
    free(nreloc);
    free(rr);
    free(relbuf.data);
    free(symtab.data);
    free(strtab.data);
    free(cmds.data);
    free(file.data);
    return true;

fail:
    free(segs);
    free(out);
    free(rows);
    free(symidx);
    free(name_off);
    free(reloff);
    free(nreloc);
    free(rr);
    free(relbuf.data);
    free(symtab.data);
    free(strtab.data);
    free(cmds.data);
    return false;
#undef FAIL
}

// The fixture object: arm64 bytes in __TEXT,__text (mov w0, #42; ret, then a
// helper `ret`), the message in __DATA,__const and an eight-byte slot in
// __DATA,__data.
void macho_fixture(MachObject *obj) {
    memset(obj, 0, sizeof(*obj));
    static const unsigned char TEXT[] = {
        0x00, 0x00, 0x00, 0x94, // bl _fixture_external
        0x00, 0x00, 0x00, 0x90, // adrp x0, _fixture_msg@PAGE
        0x00, 0x00, 0x00, 0x91, // add x0, x0, _fixture_msg@PAGEOFF
        0x00, 0x00, 0x00, 0x94, // bl __TEXT,__text (a local section target)
    };
    static const char CONST[] = "mach object\n";
    static const unsigned char DATA[24] = {0};

    MachSection s;
    memset(&s, 0, sizeof s);
    s.segname = "__TEXT";
    s.sectname = "__text";
    s.flags = TMACH_S_ATTR_PURE_INSTRUCTIONS | TMACH_S_ATTR_SOME_INSTRUCTIONS;
    s.align = 16;
    buf_init(&s.data);
    buf_add(&s.data, (const char *)TEXT, sizeof TEXT);
    vec_push(obj->sections, s);

    memset(&s, 0, sizeof s);
    s.segname = "__DATA";
    s.sectname = "__const";
    s.flags = TMACH_S_REGULAR;
    s.align = 8;
    buf_init(&s.data);
    buf_add(&s.data, CONST, sizeof CONST);
    vec_push(obj->sections, s);

    memset(&s, 0, sizeof s);
    s.segname = "__DATA";
    s.sectname = "__data";
    s.flags = TMACH_S_REGULAR;
    s.align = 8;
    buf_init(&s.data);
    buf_add(&s.data, (const char *)DATA, sizeof DATA);
    vec_push(obj->sections, s);

    MachReloc r;
    memset(&r, 0, sizeof r);
    r.type = TMACH_RELOC_BRANCH26;
    r.symbol = 5; // _fixture_external
    r.pcrel = 1;
    r.length = 2;
    vec_push(obj->sections.data[0].relocs, r);
    r.offset = 4;
    r.type = TMACH_RELOC_PAGE21;
    r.symbol = 1; // _fixture_msg
    vec_push(obj->sections.data[0].relocs, r);
    r.offset = 8;
    r.type = TMACH_RELOC_PAGEOFF12;
    r.pcrel = 0;
    vec_push(obj->sections.data[0].relocs, r);
    r.offset = 12;
    r.type = TMACH_RELOC_BRANCH26;
    r.symbol = -1;
    r.target_section = 1; // __TEXT,__text
    r.pcrel = 1;
    vec_push(obj->sections.data[0].relocs, r);

    memset(&r, 0, sizeof r);
    r.offset = 0;
    r.type = TMACH_RELOC_UNSIGNED;
    r.symbol = 1; // _fixture_msg
    r.length = 3;
    vec_push(obj->sections.data[2].relocs, r);
    r.offset = 8;
    r.type = TMACH_RELOC_SUBTRACTOR;
    r.symbol = 1; // _fixture_msg is subtracted
    vec_push(obj->sections.data[2].relocs, r);
    r.type = TMACH_RELOC_UNSIGNED;
    r.symbol = 3; // _fixture_table is added
    vec_push(obj->sections.data[2].relocs, r);
    r.offset = 16;
    r.type = TMACH_RELOC_UNSIGNED;
    r.symbol = -1;
    r.target_section = 2; // __DATA,__const
    vec_push(obj->sections.data[2].relocs, r);

    MachSymbol y;
    memset(&y, 0, sizeof y);
    y.name = "_fixture_helper";
    y.section = 0;
    y.value = 12;
    y.size = 4;
    y.bind = TMACH_BIND_LOCAL;
    vec_push(obj->symbols, y);

    memset(&y, 0, sizeof y);
    y.name = "_fixture_msg";
    y.section = 1;
    y.value = 0;
    y.size = sizeof CONST;
    y.bind = TMACH_BIND_LOCAL;
    vec_push(obj->symbols, y);

    memset(&y, 0, sizeof y);
    y.name = "_fixture_entry";
    y.section = 0;
    y.value = 0;
    y.size = 12;
    y.bind = TMACH_BIND_GLOBAL;
    vec_push(obj->symbols, y);

    memset(&y, 0, sizeof y);
    y.name = "_fixture_table";
    y.section = 2;
    y.value = 0;
    y.size = 8;
    y.bind = TMACH_BIND_GLOBAL;
    vec_push(obj->symbols, y);

    memset(&y, 0, sizeof y);
    y.name = "_fixture_weak";
    y.section = 0;
    y.value = 12;
    y.size = 4;
    y.bind = TMACH_BIND_WEAK;
    vec_push(obj->symbols, y);

    memset(&y, 0, sizeof y);
    y.name = "_fixture_external";
    y.section = -1;
    y.bind = TMACH_BIND_GLOBAL;
    vec_push(obj->symbols, y);
}
