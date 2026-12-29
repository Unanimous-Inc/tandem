// Tandem's v5.1 tiny executable writer. See tiny.h.
//
// The general layout is one ET_EXEC PT_LOAD mapping the whole file at
// 0x400000: the 64-byte ELF header, the 56-byte program header, then .text,
// .rodata, .data and finally .bss (memsz only). Section headers are omitted,
// so `size` reports zeros; every symbol resolves inside the segment instead of
// through a linker. The exit-only path emits the 80-byte header-overlapped
// form: ELF header and program header share bytes at 0x18..0x3f, and entry
// runs through the mandatory ELF magic as REX prefixes.

#include "tiny.h"

#include "elf.h"
#include "ownobj.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xff);
    p[1] = (uint8_t)(v >> 8);
}

static void put_u32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static void put_u64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static bool fail(char *err, size_t cap, const char *msg) {
    if (err && cap) snprintf(err, cap, "%s", msg);
    return false;
}

// ---- constant exit evaluation --------------------------------------------

static bool eval_func_const(const IrModule *m, const IrFunc *f, int depth,
                            uint64_t *result);

static bool eval_inst(const IrModule *m, const IrFunc *fn, const IrInst *i,
                      int64_t *vals, uint8_t *known, int depth, uint64_t *out) {
    (void)fn;
    switch (i->op) {
    case IR_CONST:
        if (i->type == IR_T_F64) return false;
        *out = (uint64_t)i->u.c.i;
        return true;
    case IR_ADD:
        if (!known[i->u.bin.a] || !known[i->u.bin.b]) return false;
        *out = (uint64_t)vals[i->u.bin.a] + (uint64_t)vals[i->u.bin.b];
        return true;
    case IR_SUB:
        if (!known[i->u.bin.a] || !known[i->u.bin.b]) return false;
        *out = (uint64_t)vals[i->u.bin.a] - (uint64_t)vals[i->u.bin.b];
        return true;
    case IR_MUL:
        if (!known[i->u.bin.a] || !known[i->u.bin.b]) return false;
        *out = (uint64_t)vals[i->u.bin.a] * (uint64_t)vals[i->u.bin.b];
        return true;
    case IR_AND:
        if (!known[i->u.bin.a] || !known[i->u.bin.b]) return false;
        *out = (uint64_t)vals[i->u.bin.a] & (uint64_t)vals[i->u.bin.b];
        return true;
    case IR_OR:
        if (!known[i->u.bin.a] || !known[i->u.bin.b]) return false;
        *out = (uint64_t)vals[i->u.bin.a] | (uint64_t)vals[i->u.bin.b];
        return true;
    case IR_XOR:
        if (!known[i->u.bin.a] || !known[i->u.bin.b]) return false;
        *out = (uint64_t)vals[i->u.bin.a] ^ (uint64_t)vals[i->u.bin.b];
        return true;
    case IR_NEG:
        if (!known[i->u.bin.a]) return false;
        *out = (uint64_t)(-(int64_t)vals[i->u.bin.a]);
        return true;
    case IR_ICMP: {
        if (!known[i->u.cmp.a] || !known[i->u.cmp.b]) return false;
        uint64_t a = (uint64_t)vals[i->u.cmp.a], b = (uint64_t)vals[i->u.cmp.b];
        bool r = false;
        switch (i->u.cmp.pred) {
        case IR_ICMP_EQ: r = a == b; break;
        case IR_ICMP_NE: r = a != b; break;
        case IR_ICMP_SLT: r = (int64_t)a < (int64_t)b; break;
        case IR_ICMP_SLE: r = (int64_t)a <= (int64_t)b; break;
        case IR_ICMP_SGT: r = (int64_t)a > (int64_t)b; break;
        case IR_ICMP_SGE: r = (int64_t)a >= (int64_t)b; break;
        case IR_ICMP_ULT: r = a < b; break;
        case IR_ICMP_ULE: r = a <= b; break;
        case IR_ICMP_UGT: r = a > b; break;
        case IR_ICMP_UGE: r = a >= b; break;
        default: return false;
        }
        *out = r ? 1 : 0;
        return true;
    }
    case IR_TRUNC:
    case IR_ZEXT:
    case IR_SEXT: {
        if (!known[i->u.conv.v]) return false;
        int bits = ir_type_bits(i->type);
        uint64_t v = (uint64_t)vals[i->u.conv.v];
        if (bits > 0 && bits < 64) {
            uint64_t mask = (1ULL << bits) - 1;
            v &= mask;
            if (i->op == IR_SEXT && (v & (1ULL << (bits - 1)))) v |= ~mask;
        }
        *out = v;
        return true;
    }
    case IR_CALL: {
        if (i->u.call.nargs != 0) return false;
        const IrFunc *callee = i->u.call.callee ? ir_module_find_func(m, i->u.call.callee) : NULL;
        if (!callee || callee->is_decl) return false;
        return eval_func_const(m, callee, depth + 1, out);
    }
    default:
        return false;
    }
}

static bool eval_func_const(const IrModule *m, const IrFunc *f, int depth,
                            uint64_t *result) {
    if (!f || f->is_decl || f->nblocks != 1 || f->nparams != 0 || depth > 16) return false;
    int64_t *vals = (int64_t *)calloc(f->nvalues ? f->nvalues : 1, sizeof(int64_t));
    uint8_t *known = (uint8_t *)calloc(f->nvalues ? f->nvalues : 1, 1);
    if (!vals || !known) {
        free(vals);
        free(known);
        return false;
    }
    bool ok = false;
    for (const IrInst *i = f->blocks[0]->first; i; i = i->next) {
        if (i->op == IR_RET) {
            if (i->u.ret.val != IR_NOVAL && i->u.ret.val < f->nvalues &&
                known[i->u.ret.val]) {
                *result = (uint64_t)vals[i->u.ret.val];
                ok = true;
            }
            break;
        }
        if (!ir_op_has_result(i->op) && i->op != IR_CONST) break;
        uint64_t v = 0;
        if (!eval_inst(m, f, i, vals, known, depth, &v)) break;
        if (i->id < f->nvalues) {
            vals[i->id] = (int64_t)v;
            known[i->id] = 1;
        }
    }
    free(vals);
    free(known);
    return ok;
}

bool tiny_const_exit(const IrModule *m, int *status) {
    if (!m) return false;
    if (m->globals) return false;
    const IrFunc *mainfn = ir_module_find_func(m, "main");
    if (!mainfn) return false;
    uint64_t v = 0;
    if (!eval_func_const(m, mainfn, 0, &v)) return false;
    *status = (int)(int32_t)(uint32_t)v;
    return true;
}

// ---- 80-byte exit-only ELF -----------------------------------------------

bool tiny_write_exit_only(const char *path, int status, char *err, size_t errcap) {
    // The template is the 80-byte ET_EXEC overlap: e_phoff is 0x18, the
    // program header shares bytes with e_entry/e_phoff/e_shoff and the ELF
    // header fields through 0x3f, and the segment maps file page 0 at
    // 0x100000000 with entry 0x100000001 so the four magic bytes execute as
    // REX prefixes before the code.
    static const uint8_t templ[80] = {
        0x7f, 0x45, 0x4c, 0x46, 0xb0, 0xe7, 0x40, 0xb7, 0x00, 0x0f, 0x05, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x3e, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x18, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x18, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x38, 0x00, 0x01, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    uint8_t buf[80];
    memcpy(buf, templ, sizeof buf);
    buf[8] = (uint8_t)(status & 0xff); // mov dil, imm8 inside "mov al, 231; mov dil, n; syscall"
    FILE *f = fopen(path, "wb");
    if (!f) {
        if (err && errcap) snprintf(err, errcap, "cannot write %s", path);
        return false;
    }
    bool ok = fwrite(buf, 1, sizeof buf, f) == sizeof buf;
    if (fclose(f) != 0) ok = false;
    if (ok) chmod(path, 0755);
    if (!ok && err && errcap) snprintf(err, errcap, "short write to %s", path);
    return ok;
}

// ---- general whole-program layout ----------------------------------------

typedef struct {
    int sec_index;
    uint64_t file_off;
    uint64_t vaddr;
    uint64_t size;
    bool nobits;
    uint64_t align;
    bool placed;
} SecPlace;

static const ElfSymbol *find_sym(const ElfObject *obj, const char *name) {
    for (int i = 0; i < obj->symbols.len; i++)
        if (strcmp(obj->symbols.data[i].name, name) == 0) return &obj->symbols.data[i];
    return NULL;
}

bool tiny_write_executable(const char *path, const char *asm_text, char *err,
                           size_t errcap) {
    ElfObject obj;
    memset(&obj, 0, sizeof obj);
    if (!own_assemble(asm_text, &obj, err, errcap)) return false;

    // Place every allocated section in one segment, file offset 0. The
    // 64-byte ELF header and 56-byte program header come first; .text and any
    // read-only constants sit immediately after them, writable data follows,
    // and NOBITS sections extend p_memsz past p_filesz.
    const uint64_t base = 0x100000000ULL; // above the 32-bit range, arbitrary
    uint64_t off = 120;
    SecPlace *places = (SecPlace *)calloc(obj.sections.len ? (size_t)obj.sections.len : 1,
                                          sizeof(SecPlace));
    if (!places) return fail(err, errcap, "out of memory");
    uint64_t filesz = 120;
    uint64_t memsz = 120;
    bool any_write = false;
    for (int i = 0; i < obj.sections.len; i++) {
        const ElfSection *s = &obj.sections.data[i];
        places[i].sec_index = i;
        places[i].nobits = s->type == TELF_SHT_NOBITS;
        places[i].size = places[i].nobits ? s->size : (uint64_t)s->data.len;
        places[i].align = s->align ? s->align : 1;
        if (!(s->flags & TELF_SHF_ALLOC) ||
            strncmp(s->name, "tandem_gc_maps", 14) == 0) {
            places[i].file_off = 0;
            places[i].vaddr = 0;
            continue;
        }
        if (s->flags & TELF_SHF_WRITE) any_write = true;
        if (places[i].nobits) continue; // placed after all file-backed sections
        uint64_t a = places[i].align > 16 ? 16 : places[i].align;
        if (strcmp(s->name, ".text") == 0) a = 1; // code needs no alignment
        if (a > 1 && off % a) off += a - (off % a);
        places[i].file_off = off;
        places[i].vaddr = base + off;
        places[i].placed = true;
        off += places[i].size;
        filesz = off;
        if (memsz < off) memsz = off;
    }
    for (int i = 0; i < obj.sections.len; i++) {
        const ElfSection *s = &obj.sections.data[i];
        if (!(s->flags & TELF_SHF_ALLOC) || !places[i].nobits ||
            strncmp(s->name, "tandem_gc_maps", 14) == 0) continue;
        uint64_t a = places[i].align > 16 ? 16 : places[i].align;
        if (strcmp(s->name, ".text") == 0) a = 1;
        if (a > 1 && memsz % a) memsz += a - (memsz % a);
        places[i].file_off = memsz; // no file bytes
        places[i].vaddr = base + memsz;
        places[i].placed = true;
        memsz += places[i].size;
        if (memsz < filesz) memsz = filesz;
    }
    filesz = off;

    uint8_t *file = (uint8_t *)calloc((size_t)(filesz ? filesz : 1), 1);
    if (!file) {
        free(places);
        return fail(err, errcap, "out of memory");
    }
    for (int i = 0; i < obj.sections.len; i++) {
        const ElfSection *s = &obj.sections.data[i];
        if (!(s->flags & TELF_SHF_ALLOC) || places[i].nobits ||
            strncmp(s->name, "tandem_gc_maps", 14) == 0) continue;
        if (s->data.len) memcpy(file + places[i].file_off, s->data.data, s->data.len);
    }

    // Resolve every symbol to its final virtual address.
    uint64_t *sym_addr = (uint64_t *)calloc(obj.symbols.len ? (size_t)obj.symbols.len : 1,
                                            sizeof(uint64_t));
    uint8_t *sym_ok = (uint8_t *)calloc(obj.symbols.len ? (size_t)obj.symbols.len : 1, 1);
    if (!sym_addr || !sym_ok) {
        free(file);
        free(places);
        free(sym_addr);
        free(sym_ok);
        return fail(err, errcap, "out of memory");
    }
    for (int i = 0; i < obj.symbols.len; i++) {
        const ElfSymbol *sy = &obj.symbols.data[i];
        if (sy->section >= 0 && sy->section < obj.sections.len) {
            sym_addr[i] = places[sy->section].vaddr + sy->value;
            sym_ok[i] = 1;
        } else if (sy->section == TELF_SHN_ABS) {
            sym_addr[i] = sy->value;
            sym_ok[i] = 1;
        }
    }

    // Apply the relocations locally.
    for (int r = 0; r < obj.relocs.len; r++) {
        const ElfReloc *rl = &obj.relocs.data[r];
        int si = -1;
        for (int i = 0; i < obj.symbols.len; i++)
            if (strcmp(obj.symbols.data[i].name, rl->symbol) == 0) {
                si = i;
                break;
            }
        if (si < 0 || !sym_ok[si]) {
            if (err && errcap)
                snprintf(err, errcap,
                         "--tiny links no external symbols and '%s' has no definition",
                         rl->symbol);
            free(file);
            free(places);
            free(sym_addr);
            free(sym_ok);
            return false;
        }
        if (rl->section < 0 || rl->section >= obj.sections.len) {
            free(file);
            free(places);
            free(sym_addr);
            free(sym_ok);
            return fail(err, errcap, "relocation names an out-of-range section");
        }
        SecPlace *sp = &places[rl->section];
        if (!sp->placed) continue; // e.g. GC metadata not present in --tiny
        if (sp->nobits || rl->offset > sp->size) {
            free(file);
            free(places);
            free(sym_addr);
            free(sym_ok);
            return fail(err, errcap, "relocation is outside its section");
        }
        uint64_t P = sp->vaddr + rl->offset;
        uint64_t S = sym_addr[si];
        uint64_t val = S + (uint64_t)rl->addend;
        uint8_t *at = file + sp->file_off + rl->offset;
        bool fits = true;
        switch (rl->type) {
        case TELF_R_X86_64_PC32:
        case TELF_R_X86_64_PLT32: {
            int64_t d = (int64_t)(val - P);
            if (rl->offset + 4 > sp->size) fits = false;
            else put_u32(at, (uint32_t)(int32_t)d);
            break;
        }
        case TELF_R_X86_64_64:
            if (rl->offset + 8 > sp->size) fits = false;
            else put_u64(at, val);
            break;
        case TELF_R_X86_64_32:
        case TELF_R_X86_64_32S:
            if (rl->offset + 4 > sp->size) fits = false;
            else put_u32(at, (uint32_t)val);
            break;
        default:
            fits = false;
            break;
        }
        if (!fits) {
            if (err && errcap)
                snprintf(err, errcap,
                         "--tiny cannot apply relocation type %u against '%s'",
                         rl->type, rl->symbol);
            free(file);
            free(places);
            free(sym_addr);
            free(sym_ok);
            return false;
        }
    }

    const ElfSymbol *entry_sym = find_sym(&obj, "_start");
    int entry_idx = -1;
    for (int i = 0; i < obj.symbols.len; i++)
        if (strcmp(obj.symbols.data[i].name, "_start") == 0) entry_idx = i;
    if (!entry_sym || entry_idx < 0 || !sym_ok[entry_idx]) {
        free(file);
        free(places);
        free(sym_addr);
        free(sym_ok);
        return fail(err, errcap, "--tiny needs a _start entry symbol");
    }
    uint64_t entry = sym_addr[entry_idx];

    // ELF header.
    uint8_t *eh = file;
    eh[0] = 0x7f;
    eh[1] = 'E';
    eh[2] = 'L';
    eh[3] = 'F';
    eh[4] = 2; // ELFCLASS64
    eh[5] = 1; // ELFDATA2LSB
    eh[6] = 1; // EV_CURRENT
    put_u16(eh + 16, 2);        // ET_EXEC
    put_u16(eh + 18, TELF_EM_X86_64);
    put_u32(eh + 20, 1);
    put_u64(eh + 24, entry);
    put_u64(eh + 32, 64);       // e_phoff
    put_u64(eh + 40, 0);        // no section header table
    put_u32(eh + 48, 0);
    put_u16(eh + 52, 64);
    put_u16(eh + 54, 56);
    put_u16(eh + 56, 1);
    put_u16(eh + 58, 0);
    put_u16(eh + 60, 0);
    put_u16(eh + 62, 0);

    // One PT_LOAD for the whole image.
    uint8_t *ph = file + 64;
    put_u32(ph + 0, 1); // PT_LOAD
    put_u32(ph + 4, 4 | 1 | (any_write ? 2 : 0)); // R, X, W when needed
    put_u64(ph + 8, 0);
    put_u64(ph + 16, base);
    put_u64(ph + 24, base);
    put_u64(ph + 32, filesz);
    put_u64(ph + 40, memsz < filesz ? filesz : memsz);
    put_u64(ph + 48, 0x1000);

    FILE *f = fopen(path, "wb");
    if (!f) {
        free(file);
        free(places);
        free(sym_addr);
        free(sym_ok);
        if (err && errcap) snprintf(err, errcap, "cannot write %s", path);
        return false;
    }
    bool ok = fwrite(file, 1, (size_t)filesz, f) == (size_t)filesz;
    if (fclose(f) != 0) ok = false;
    if (ok) chmod(path, 0755);
    free(file);
    free(places);
    free(sym_addr);
    free(sym_ok);
    if (!ok && err && errcap) snprintf(err, errcap, "short write to %s", path);
    return ok;
}
