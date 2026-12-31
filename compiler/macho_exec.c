// 64-bit arm64 Mach-O executables: layout, relocation resolution and writing.

#include "macho_exec.h"

#include "arm64_macho.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint64_t align_up64(uint64_t v, uint64_t a) {
    if (a < 1) a = 1;
    return (v + a - 1) / a * a;
}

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

static void put_be32(Buf *b, uint32_t v) {
    put_u8(b, (uint8_t)(v >> 24));
    put_u8(b, (uint8_t)(v >> 16));
    put_u8(b, (uint8_t)(v >> 8));
    put_u8(b, (uint8_t)v);
}

static void put_zeros(Buf *b, uint64_t n) {
    for (uint64_t i = 0; i < n; i++) put_u8(b, 0);
}

static void put_name16(Buf *b, const char *name) {
    size_t n = strlen(name);
    buf_add(b, name, n);
    put_zeros(b, 16 - n);
}

static uint32_t align_exp(uint64_t a) {
    uint32_t e = 0;
    while ((a >> e) > 1) e++;
    return e;
}

static uint32_t rd32(const Buf *b, uint64_t off) {
    const unsigned char *p = (const unsigned char *)b->data + off;
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void wr32(Buf *b, uint64_t off, uint32_t v) {
    unsigned char *p = (unsigned char *)b->data + off;
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)((v >> 8) & 0xff);
    p[2] = (uint8_t)((v >> 16) & 0xff);
    p[3] = (uint8_t)((v >> 24) & 0xff);
}

static void wr64(Buf *b, uint64_t off, uint64_t v) {
    wr32(b, off, (uint32_t)(v & 0xffffffffu));
    wr32(b, off + 4, (uint32_t)(v >> 32));
}

static uint64_t section_size(const MachSection *s) {
    return (s->flags & 0xff) == TMACH_S_ZEROFILL ? s->size : (uint64_t)s->data.len;
}

static const char ADHOC_ID[] = "tandem.arm64";

static uint32_t adhoc_sig_size(void) {
    uint32_t cdlen = 44u + (uint32_t)sizeof ADHOC_ID;
    return (uint32_t)align_up64(20u + cdlen, 8);
}

static void put_adhoc_sig(Buf *sig, uint32_t code_limit) {
    uint32_t cdlen = 44u + (uint32_t)sizeof ADHOC_ID;
    uint32_t total = adhoc_sig_size();
    put_be32(sig, 0xfade0cc0u); // CSMAGIC_EMBEDDED_SIGNATURE
    put_be32(sig, total);
    put_be32(sig, 1); // one blob
    put_be32(sig, 0); // CSSLOT_CODEDIRECTORY
    put_be32(sig, 20); // offset of the CodeDirectory
    put_be32(sig, 0xfade0c02u); // CSMAGIC_CODEDIRECTORY
    put_be32(sig, cdlen);
    put_be32(sig, 0x00020000u); // version
    put_be32(sig, 0x2u); // CS_ADHOC
    put_be32(sig, cdlen); // hashOffset (no code slots yet)
    put_be32(sig, 44); // identOffset
    put_be32(sig, 0); // nSpecialSlots
    put_be32(sig, 0); // nCodeSlots
    put_be32(sig, code_limit);
    put_u8(sig, 32); // hashSize
    put_u8(sig, 2); // hashType SHA-256
    put_u8(sig, 0); // platform
    put_u8(sig, 12); // pageSize 4096
    put_be32(sig, 0); // spare2
    buf_add(sig, ADHOC_ID, sizeof ADHOC_ID);
    put_zeros(sig, total - sig->len);
}

static void put_segment_cmd(Buf *b, const char *name, uint64_t vmaddr, uint64_t vmsize,
                            uint64_t fileoff, uint64_t filesize, uint32_t maxprot,
                            uint32_t initprot, const MachObject *obj, const int *idx,
                            int nidx, const uint64_t *sec_addr,
                            const uint64_t *sec_fileoff, const uint64_t *sec_size) {
    put_u32(b, TMACH_LC_SEGMENT_64);
    put_u32(b, (uint32_t)(72 + 80 * nidx));
    put_name16(b, name);
    put_u64(b, vmaddr);
    put_u64(b, vmsize);
    put_u64(b, fileoff);
    put_u64(b, filesize);
    put_u32(b, maxprot);
    put_u32(b, initprot);
    put_u32(b, (uint32_t)nidx);
    put_u32(b, 0); // flags
    for (int k = 0; k < nidx; k++) {
        int i = idx[k];
        const MachSection *s = &obj->sections.data[i];
        put_name16(b, s->sectname);
        put_name16(b, s->segname);
        put_u64(b, sec_addr[i]);
        put_u64(b, sec_size[i]);
        put_u32(b, (uint32_t)sec_fileoff[i]);
        put_u32(b, align_exp(s->align ? s->align : 1));
        put_u32(b, 0); // reloff
        put_u32(b, 0); // nreloc
        put_u32(b, s->flags);
        put_u32(b, 0);
        put_u32(b, 0);
        put_u32(b, 0);
    }
}

static bool resolve_reloc(const MachObject *obj, int sec, const MachReloc *r,
                          uint64_t *sec_addr, uint64_t *sec_size, Buf *data,
                          char *err, size_t errcap) {
    if (r->scattered) {
        if (err && errcap) snprintf(err, errcap, "scattered relocations are not valid in an executable");
        return false;
    }
    uint64_t width = 1ull << r->length;
    if (r->offset + width > sec_size[sec] || r->offset + width < r->offset) {
        if (err && errcap) snprintf(err, errcap, "relocation in section %s runs past the section", obj->sections.data[sec].sectname);
        return false;
    }
    uint64_t target = 0;
    if (r->symbol >= 0) {
        if (r->symbol >= obj->symbols.len) {
            if (err && errcap) snprintf(err, errcap, "relocation names a missing symbol");
            return false;
        }
        const MachSymbol *y = &obj->symbols.data[r->symbol];
        if (y->section < 0) {
            if (err && errcap)
                snprintf(err, errcap, "undefined symbol %s has no executable binding", y->name);
            return false;
        }
        target = sec_addr[y->section] + y->value;
    } else {
        if (r->target_section < 1 || r->target_section > (uint32_t)obj->sections.len) {
            if (err && errcap) snprintf(err, errcap, "relocation names an invalid section");
            return false;
        }
        target = sec_addr[r->target_section - 1];
    }
    uint64_t pc = sec_addr[sec] + r->offset;
    switch (r->type) {
        case TMACH_RELOC_BRANCH26: {
            int64_t delta = (int64_t)target - (int64_t)pc;
            if ((delta & 3) != 0 || delta < -(1LL << 27) || delta >= (1LL << 27)) {
                if (err && errcap) snprintf(err, errcap, "BRANCH26 target is out of range");
                return false;
            }
            uint32_t w = rd32(data, r->offset);
            w = (w & ~0x03ffffffu) | ((uint32_t)(delta >> 2) & 0x03ffffffu);
            wr32(data, r->offset, w);
            return true;
        }
        case TMACH_RELOC_PAGE21: {
            int64_t pages = (int64_t)(target >> 12) - (int64_t)(pc >> 12);
            if (pages < -(1LL << 20) || pages >= (1LL << 20)) {
                if (err && errcap) snprintf(err, errcap, "PAGE21 target is out of range");
                return false;
            }
            uint32_t imm = (uint32_t)pages & 0x1fffffu;
            uint32_t w = rd32(data, r->offset);
            w &= ~((3u << 29) | (0x7ffffu << 5));
            w |= (imm & 3u) << 29;
            w |= ((imm >> 2) & 0x7ffffu) << 5;
            wr32(data, r->offset, w);
            return true;
        }
        case TMACH_RELOC_PAGEOFF12: {
            uint32_t imm = (uint32_t)(target & 0xfffu);
            uint32_t w = rd32(data, r->offset);
            w = (w & ~(0xfffu << 10)) | (imm << 10);
            wr32(data, r->offset, w);
            return true;
        }
        case TMACH_RELOC_UNSIGNED:
            if (r->length == 3) wr64(data, r->offset, target);
            else wr32(data, r->offset, (uint32_t)target);
            return true;
        default:
            if (err && errcap)
                snprintf(err, errcap, "unsupported relocation type %u in an executable", r->type);
            return false;
    }
}

bool macho_exec_build(const MachObject *obj, const char *entry, Buf *out, char *err,
                      size_t errcap) {
#define FAIL(...)                                                    \
    do {                                                             \
        if (err && errcap) snprintf(err, errcap, __VA_ARGS__);       \
        goto fail;                                                   \
    } while (0)
    int nsec = 0;
    int *tex = NULL, *dat = NULL, *tex_n = NULL, *ord = NULL;
    uint64_t *sec_addr = NULL, *sec_off = NULL, *sec_sz = NULL;
    Buf *patched = NULL;
    int *order = NULL;
    uint32_t *strx = NULL;
    Buf strtab, symtab, sig, cmds, file;
    buf_init(&strtab);
    buf_init(&symtab);
    buf_init(&sig);
    buf_init(&cmds);
    buf_init(&file);
    if (!obj || !entry || !out) FAIL("missing executable input");
    nsec = obj->sections.len;
    if (nsec <= 0) FAIL("executable has no sections");

    int ntext = 0, ndata = 0;
    for (int i = 0; i < nsec; i++) {
        const char *seg = obj->sections.data[i].segname;
        if (strcmp(seg, "__TEXT") == 0) ntext++;
        else if (strcmp(seg, "__DATA") == 0) ndata++;
        else FAIL("section %s is in unsupported segment %s",
                  obj->sections.data[i].sectname, seg);
    }
    if (ntext == 0) FAIL("executable has no __TEXT sections");

    tex = calloc((size_t)ntext, sizeof(int));
    dat = calloc((size_t)(ndata ? ndata : 1), sizeof(int));
    tex_n = calloc((size_t)nsec, sizeof(int)); // 1 when the section is __TEXT
    ord = calloc((size_t)nsec, sizeof(int));
    sec_addr = calloc((size_t)nsec, sizeof(uint64_t));
    sec_off = calloc((size_t)nsec, sizeof(uint64_t));
    sec_sz = calloc((size_t)nsec, sizeof(uint64_t));
    patched = calloc((size_t)nsec, sizeof(Buf));
    if (!tex || !dat || !tex_n || !ord || !sec_addr || !sec_off || !sec_sz || !patched)
        FAIL("out of memory");
    int ti = 0, di = 0;
    for (int i = 0; i < nsec; i++) {
        const MachSection *s = &obj->sections.data[i];
        if (strcmp(s->segname, "__TEXT") == 0) {
            tex[ti++] = i;
            tex_n[i] = 1;
            ord[i] = ti;
        } else {
            dat[di++] = i;
            ord[i] = ntext + di;
        }
        sec_sz[i] = section_size(s);
        buf_init(&patched[i]);
        if ((s->flags & 0xff) != TMACH_S_ZEROFILL && s->data.len)
            buf_add(&patched[i], s->data.data, s->data.len);
    }

    const char *dylinker = "/usr/lib/dyld";
    uint32_t dylinker_cmd = (uint32_t)align_up64(12 + strlen(dylinker) + 1, 8);
    uint32_t dylinker_pad = dylinker_cmd - 12 - (uint32_t)(strlen(dylinker) + 1);
    uint64_t sizeofcmds = 72 + (72 + 80ull * (uint64_t)ntext) +
                          (72 + 80ull * (uint64_t)ndata) + 72 + 24 + 80 +
                          (uint64_t)dylinker_cmd + 24 + 24 + 16;
    uint64_t text_fileoff = align_up64(32 + sizeofcmds, 16);
    const uint64_t text_vmaddr = 0x100000000ull;

    uint64_t cursor = text_fileoff;
    for (int k = 0; k < ntext; k++) {
        int i = tex[k];
        uint64_t a = obj->sections.data[i].align ? obj->sections.data[i].align : 1;
        cursor = align_up64(cursor, a);
        sec_off[i] = cursor;
        sec_addr[i] = text_vmaddr + cursor;
        cursor += sec_sz[i];
    }
    uint64_t text_seg_size = align_up64(cursor, 0x4000);
    uint64_t data_fileoff = align_up64(cursor, 0x4000);
    uint64_t data_vmaddr = text_vmaddr + data_fileoff;
    uint64_t data_cursor = 0;
    for (int k = 0; k < ndata; k++) {
        int i = dat[k];
        uint64_t a = obj->sections.data[i].align ? obj->sections.data[i].align : 1;
        data_cursor = align_up64(data_cursor, a);
        sec_off[i] = data_fileoff + data_cursor;
        sec_addr[i] = data_vmaddr + data_cursor;
        data_cursor += sec_sz[i];
    }
    uint64_t data_seg_filesize = data_cursor;
    uint64_t data_seg_vmsize = align_up64(data_cursor, 0x4000);
    uint64_t linkedit_fileoff = align_up64(data_fileoff + data_cursor, 0x4000);
    uint64_t linkedit_vmaddr = text_vmaddr + linkedit_fileoff;

    // Resolve every relocation in the section copies.
    for (int i = 0; i < nsec; i++) {
        const MachSection *s = &obj->sections.data[i];
        for (int j = 0; j < s->relocs.len; j++) {
            if (!resolve_reloc(obj, i, &s->relocs.data[j], sec_addr, sec_sz,
                               &patched[i], err, errcap))
                goto fail;
        }
    }

    // Build the symbol table ordering (locals first) and string table.
    int nsym = 0, nlocal = 0;
    for (int i = 0; i < obj->symbols.len; i++)
        if (obj->symbols.data[i].section >= 0) nsym++;
    if (nsym == 0) FAIL("executable has no symbols");
    order = calloc((size_t)nsym, sizeof(int));
    strx = calloc((size_t)obj->symbols.len, sizeof(uint32_t));
    if (!order || !strx) FAIL("out of memory");
    put_u8(&strtab, 0);
    int oi = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < obj->symbols.len; i++) {
            const MachSymbol *y = &obj->symbols.data[i];
            if (y->section < 0) continue;
            bool local = y->bind == TMACH_BIND_LOCAL;
            if ((pass == 0) != local) continue;
            order[oi++] = i;
            if (local) nlocal++;
            strx[i] = (uint32_t)strtab.len;
            buf_str(&strtab, y->name);
            put_u8(&strtab, 0);
        }
    }

    char entry_name[256];
    if (entry[0] == '_') snprintf(entry_name, sizeof entry_name, "%s", entry);
    else snprintf(entry_name, sizeof entry_name, "_%s", entry);
    int entry_sym = -1;
    for (int k = 0; k < nsym; k++) {
        int i = order[k];
        if (strcmp(obj->symbols.data[i].name, entry_name) == 0) {
            entry_sym = i;
            break;
        }
    }
    if (entry_sym < 0) FAIL("entry symbol %s is not defined", entry_name);
    const MachSymbol *es = &obj->symbols.data[entry_sym];
    if (es->section < 0 || !tex_n[es->section])
        FAIL("entry symbol %s is not in __TEXT", entry_name);
    uint64_t entry_addr = sec_addr[es->section] + es->value;
    if (entry_addr < text_vmaddr) FAIL("entry symbol %s has an invalid address", entry_name);
    uint64_t entryoff = entry_addr - text_vmaddr;

    for (int k = 0; k < nsym; k++) {
        int i = order[k];
        const MachSymbol *y = &obj->symbols.data[i];
        uint8_t n_type = (uint8_t)(TMACH_N_SECT |
                                   (y->bind == TMACH_BIND_LOCAL ? 0 : TMACH_N_EXT));
        uint16_t n_desc = y->bind == TMACH_BIND_WEAK ? TMACH_N_WEAK_DEF : 0;
        put_u32(&symtab, strx[i]);
        put_u8(&symtab, n_type);
        put_u8(&symtab, (uint8_t)ord[y->section]);
        put_u16(&symtab, n_desc);
        put_u64(&symtab, sec_addr[y->section] + y->value);
    }

    uint64_t symoff = linkedit_fileoff;
    uint64_t stroff = symoff + (uint64_t)symtab.len;
    uint64_t cs_off = align_up64(stroff + strtab.len, 16);
    put_adhoc_sig(&sig, (uint32_t)cs_off);
    uint64_t linkedit_filesize = cs_off + sig.len - linkedit_fileoff;
    uint64_t linkedit_vmsize = align_up64(linkedit_filesize, 0x4000);

    put_segment_cmd(&cmds, "__PAGEZERO", 0, text_vmaddr, 0, 0, 0, 0, obj, NULL, 0,
                    sec_addr, sec_off, sec_sz);
    put_segment_cmd(&cmds, "__TEXT", text_vmaddr, text_seg_size, 0, text_seg_size, 7, 5,
                    obj, tex, ntext, sec_addr, sec_off, sec_sz);
    put_segment_cmd(&cmds, "__DATA", data_vmaddr, data_seg_vmsize, data_fileoff,
                    data_seg_filesize, 7, 3, obj, dat, ndata, sec_addr, sec_off, sec_sz);
    put_segment_cmd(&cmds, "__LINKEDIT", linkedit_vmaddr, linkedit_vmsize,
                    linkedit_fileoff, linkedit_filesize, 1, 1, obj, NULL, 0, sec_addr,
                    sec_off, sec_sz);
    put_u32(&cmds, TMACH_LC_SYMTAB);
    put_u32(&cmds, 24);
    put_u32(&cmds, (uint32_t)symoff);
    put_u32(&cmds, (uint32_t)nsym);
    put_u32(&cmds, (uint32_t)stroff);
    put_u32(&cmds, (uint32_t)strtab.len);
    put_u32(&cmds, TMACH_LC_DYSYMTAB);
    put_u32(&cmds, 80);
    put_u32(&cmds, 0);
    put_u32(&cmds, (uint32_t)nlocal);
    put_u32(&cmds, (uint32_t)nlocal);
    put_u32(&cmds, (uint32_t)(nsym - nlocal));
    put_u32(&cmds, (uint32_t)nsym);
    put_u32(&cmds, 0);
    for (int i = 0; i < 12; i++) put_u32(&cmds, 0);
    put_u32(&cmds, TMACH_LC_LOAD_DYLINKER);
    put_u32(&cmds, dylinker_cmd);
    put_u32(&cmds, 12);
    buf_add(&cmds, dylinker, strlen(dylinker) + 1);
    put_zeros(&cmds, dylinker_pad);
    put_u32(&cmds, TMACH_LC_MAIN);
    put_u32(&cmds, 24);
    put_u64(&cmds, entryoff);
    put_u64(&cmds, 0);
    put_u32(&cmds, TMACH_LC_BUILD_VERSION);
    put_u32(&cmds, 24);
    put_u32(&cmds, TMACH_PLATFORM_MACOS);
    put_u32(&cmds, 14u << 16);
    put_u32(&cmds, 14u << 16);
    put_u32(&cmds, 0);
    put_u32(&cmds, TMACH_LC_CODE_SIGNATURE);
    put_u32(&cmds, 16);
    put_u32(&cmds, (uint32_t)cs_off);
    put_u32(&cmds, (uint32_t)sig.len);
    if (cmds.len != sizeofcmds) FAIL("internal load-command size mismatch");

    put_u32(&file, TMACH_MAGIC_64);
    put_u32(&file, TMACH_CPU_TYPE_ARM64);
    put_u32(&file, TMACH_CPU_SUBTYPE_ARM64_ALL);
    put_u32(&file, TMACH_MH_EXECUTE);
    put_u32(&file, 10);
    put_u32(&file, (uint32_t)sizeofcmds);
    put_u32(&file, TMACH_MH_NOUNDEFS | TMACH_MH_DYLDLINK | TMACH_MH_TWOLEVEL | TMACH_MH_PIE);
    put_u32(&file, 0);
    buf_add(&file, cmds.data, cmds.len);

    for (int pass = 0; pass < 2; pass++) {
        int count = pass == 0 ? ntext : ndata;
        const int *idx = pass == 0 ? tex : dat;
        for (int k = 0; k < count; k++) {
            int i = idx[k];
            const MachSection *s = &obj->sections.data[i];
            if ((s->flags & 0xff) == TMACH_S_ZEROFILL) continue;
            while (file.len < sec_off[i]) put_u8(&file, 0);
            if (patched[i].len) buf_add(&file, patched[i].data, patched[i].len);
        }
    }
    while (file.len < symoff) put_u8(&file, 0);
    if (symtab.len) buf_add(&file, symtab.data, symtab.len);
    if (strtab.len) buf_add(&file, strtab.data, strtab.len);
    while (file.len < cs_off) put_u8(&file, 0);
    buf_add(&file, sig.data, sig.len);

    *out = file;
    file.data = NULL;
    free(tex);
    free(dat);
    free(tex_n);
    free(ord);
    free(sec_addr);
    free(sec_off);
    free(sec_sz);
    free(order);
    free(strx);
    for (int i = 0; i < nsec; i++) free(patched[i].data);
    free(patched);
    free(cmds.data);
    free(symtab.data);
    free(strtab.data);
    free(sig.data);
    free(file.data);
    return true;

fail:
    free(tex);
    free(dat);
    free(tex_n);
    free(ord);
    free(sec_addr);
    free(sec_off);
    free(sec_sz);
    free(order);
    free(strx);
    if (patched) {
        for (int i = 0; i < nsec; i++) free(patched[i].data);
        free(patched);
    }
    free(cmds.data);
    free(symtab.data);
    free(strtab.data);
    free(sig.data);
    free(file.data);
    return false;
#undef FAIL
}

bool macho_exec_write(const char *path, const MachObject *obj, const char *entry,
                      char *err, size_t errcap) {
    Buf out;
    buf_init(&out);
    if (!macho_exec_build(obj, entry, &out, err, errcap)) {
        free(out.data);
        return false;
    }
    FILE *f = fopen(path, "wb");
    if (!f) {
        if (err && errcap) snprintf(err, errcap, "cannot write %s: %s", path, strerror(errno));
        free(out.data);
        return false;
    }
    bool wrote = fwrite(out.data, 1, out.len, f) == out.len;
    int closed = fclose(f);
    free(out.data);
    if (!wrote || closed != 0) {
        if (err && errcap) snprintf(err, errcap, "cannot write %s: %s", path, strerror(errno));
        return false;
    }
    return true;
}

bool arm64_macho_exec_build(const IrModule *m, const char *entry, Buf *out, char *err,
                            size_t errcap) {
    Arm64Code code;
    arm64_code_init(&code);
    if (!arm64_emit_module(m, &code)) {
        if (err && errcap) snprintf(err, errcap, "arm64 code generation failed");
        arm64_code_free(&code);
        return false;
    }
    MachObject obj;
    bool ok = arm64_macho_build(m, &code, &obj, err, errcap);
    if (ok) ok = macho_exec_build(&obj, entry, out, err, errcap);
    arm64_code_free(&code);
    return ok;
}

bool arm64_macho_exec_write(const IrModule *m, const char *entry, const char *path,
                            char *err, size_t errcap) {
    Buf out;
    buf_init(&out);
    if (!arm64_macho_exec_build(m, entry, &out, err, errcap)) {
        free(out.data);
        return false;
    }
    FILE *f = fopen(path, "wb");
    if (!f) {
        if (err && errcap) snprintf(err, errcap, "cannot write %s: %s", path, strerror(errno));
        free(out.data);
        return false;
    }
    bool wrote = fwrite(out.data, 1, out.len, f) == out.len;
    int closed = fclose(f);
    free(out.data);
    if (!wrote || closed != 0) {
        if (err && errcap) snprintf(err, errcap, "cannot write %s: %s", path, strerror(errno));
        return false;
    }
    return true;
}
