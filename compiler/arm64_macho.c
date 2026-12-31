// IR -> arm64 -> Mach-O 64 relocatable object.

#include "arm64_macho.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    const char *ir_name;
    int symbol;
} NameIndex;

typedef struct {
    int section;
    uint64_t offset;
    const char *target;
} DataPointer;

static void set_err(char *err, size_t cap, const char *msg) {
    if (err && cap) snprintf(err, cap, "%s", msg);
}

static char *macho_symbol_name(const char *name) {
    if (name[0] == '_') return arena_strdup(name);
    size_t n = strlen(name);
    char *out = (char *)arena_alloc(n + 2);
    out[0] = '_';
    memcpy(out + 1, name, n + 1);
    return out;
}

static int find_named(const NameIndex *names, size_t nnames, const char *name) {
    for (size_t i = 0; i < nnames; i++)
        if (strcmp(names[i].ir_name, name) == 0) return names[i].symbol;
    return -1;
}

static int section_for(MachObject *out, const char *segname, const char *sectname,
                       uint32_t flags, uint64_t align) {
    for (int i = 0; i < out->sections.len; i++) {
        MachSection *s = &out->sections.data[i];
        if (strcmp(s->segname, segname) == 0 && strcmp(s->sectname, sectname) == 0)
            return i;
    }
    MachSection s;
    memset(&s, 0, sizeof s);
    s.segname = segname;
    s.sectname = sectname;
    s.flags = flags;
    s.align = align;
    buf_init(&s.data);
    vec_push(out->sections, s);
    return out->sections.len - 1;
}

static void pad_to(Buf *b, uint64_t align) {
    if (!align) return;
    while (b->len % align) buf_char(b, '\0');
}

static bool add_symbol(MachObject *out, NameIndex **names, size_t *nnames,
                       size_t *capnames, const char *ir_name, int section,
                       uint64_t value, uint64_t size, uint8_t bind,
                       char *err, size_t errcap) {
    int existing = find_named(*names, *nnames, ir_name);
    if (existing >= 0) {
        set_err(err, errcap, "duplicate object symbol for one IR name");
        return false;
    }
    MachSymbol y;
    memset(&y, 0, sizeof y);
    y.name = macho_symbol_name(ir_name);
    y.section = section;
    y.value = value;
    y.size = size;
    y.bind = bind;
    vec_push(out->symbols, y);
    if (*nnames == *capnames) {
        *capnames = *capnames ? *capnames * 2 : 16;
        *names = (NameIndex *)realloc(*names, *capnames * sizeof **names);
        if (!*names) abort();
    }
    (*names)[(*nnames)++] = (NameIndex){ir_name, out->symbols.len - 1};
    return true;
}

static int ensure_undefined(MachObject *out, NameIndex **names, size_t *nnames,
                            size_t *capnames, const char *ir_name,
                            uint8_t bind, char *err, size_t errcap) {
    int existing = find_named(*names, *nnames, ir_name);
    if (existing >= 0) return existing;
    if (!add_symbol(out, names, nnames, capnames, ir_name, -1, 0, 0, bind,
                    err, errcap))
        return -1;
    return find_named(*names, *nnames, ir_name);
}

bool arm64_macho_build(const IrModule *m, const Arm64Code *code, MachObject *out,
                       char *err, size_t errcap) {
    memset(out, 0, sizeof *out);
    NameIndex *names = NULL;
    size_t nnames = 0, capnames = 0;
    DataPointer *ptrs = NULL;
    size_t nptrs = 0, capptrs = 0;

    int text = section_for(out, "__TEXT", "__text",
                           TMACH_S_ATTR_PURE_INSTRUCTIONS |
                               TMACH_S_ATTR_SOME_INSTRUCTIONS,
                           16);
    Buf *tb = &out->sections.data[text].data;
    for (size_t i = 0; i < code->nwords; i++) {
        uint32_t w = code->words[i];
        buf_char(tb, (char)(w & 0xff));
        buf_char(tb, (char)((w >> 8) & 0xff));
        buf_char(tb, (char)((w >> 16) & 0xff));
        buf_char(tb, (char)((w >> 24) & 0xff));
    }

    for (const IrGlobal *g = m->globals; g; g = g->next) {
        uint8_t bind = g->is_internal ? TMACH_BIND_LOCAL : TMACH_BIND_GLOBAL;
        if (g->is_extern) continue;
        const char *seg = g->is_const ? "__DATA" : "__DATA";
        const char *sect = g->is_const ? "__const" : "__data";
        int si = section_for(out, seg, sect, TMACH_S_REGULAR, 8);
        MachSection *s = &out->sections.data[si];
        uint64_t align = g->align ? g->align : 1;
        if (align > s->align) s->align = align;
        pad_to(&s->data, align);
        uint64_t off = s->data.len;
        if (g->init_len > g->size) {
            set_err(err, errcap, "global data longer than its declared size");
            goto fail;
        }
        for (uint64_t i = 0; i < g->size; i++) {
            uint8_t b = (g->init && i < g->init_len) ? g->init[i] : 0;
            buf_char(&s->data, (char)b);
        }
        if (g->ptr_init) {
            if (g->size < 8) {
                set_err(err, errcap, "pointer global is smaller than eight bytes");
                goto fail;
            }
            if (nptrs == capptrs) {
                capptrs = capptrs ? capptrs * 2 : 8;
                ptrs = (DataPointer *)realloc(ptrs, capptrs * sizeof *ptrs);
                if (!ptrs) abort();
            }
            ptrs[nptrs++] = (DataPointer){si, off, g->ptr_init};
        }
        if (!add_symbol(out, &names, &nnames, &capnames, g->name, si, off, g->size,
                        bind, err, errcap))
            goto fail;
    }

    for (const IrFunc *f = m->funcs; f; f = f->next) {
        uint8_t bind = f->is_internal ? TMACH_BIND_LOCAL : TMACH_BIND_GLOBAL;
        if (f->is_decl) continue;
        const Arm64Func *af = NULL;
        for (size_t k = 0; k < code->nfuncs; k++) {
            if (strcmp(code->funcs[k].name, f->name) == 0) {
                af = &code->funcs[k];
                break;
            }
        }
        if (!af) {
            set_err(err, errcap, "arm64 code has no entry for an IR function");
            goto fail;
        }
        if (!add_symbol(out, &names, &nnames, &capnames, f->name, text,
                        (uint64_t)af->word * 4, (uint64_t)af->nwords * 4, bind,
                        err, errcap))
            goto fail;
    }

    for (const IrGlobal *g = m->globals; g; g = g->next) {
        if (!g->is_extern) continue;
        uint8_t bind = g->is_internal ? TMACH_BIND_LOCAL : TMACH_BIND_GLOBAL;
        if (ensure_undefined(out, &names, &nnames, &capnames, g->name, bind,
                             err, errcap) < 0)
            goto fail;
    }
    for (const IrFunc *f = m->funcs; f; f = f->next) {
        if (!f->is_decl) continue;
        uint8_t bind = f->is_internal ? TMACH_BIND_LOCAL : TMACH_BIND_GLOBAL;
        if (ensure_undefined(out, &names, &nnames, &capnames, f->name, bind,
                             err, errcap) < 0)
            goto fail;
    }

    for (size_t i = 0; i < code->nrelocs; i++) {
        const struct Arm64Reloc *r = &code->relocs[i];
        int si = ensure_undefined(out, &names, &nnames, &capnames, r->symbol,
                                  TMACH_BIND_GLOBAL, err, errcap);
        if (si < 0) goto fail;
        MachReloc mr;
        memset(&mr, 0, sizeof mr);
        mr.offset = (uint64_t)r->word * 4;
        mr.symbol = si;
        mr.length = 2;
        if (r->kind == ARM64_RELOC_BRANCH26) {
            mr.type = TMACH_RELOC_BRANCH26;
            mr.pcrel = 1;
        } else if (r->kind == ARM64_RELOC_PAGE21) {
            mr.type = TMACH_RELOC_PAGE21;
            mr.pcrel = 1;
        } else {
            mr.type = TMACH_RELOC_PAGEOFF12;
            mr.pcrel = 0;
        }
        vec_push(out->sections.data[text].relocs, mr);
    }

    for (size_t i = 0; i < nptrs; i++) {
        int si = ensure_undefined(out, &names, &nnames, &capnames, ptrs[i].target,
                                  TMACH_BIND_GLOBAL, err, errcap);
        if (si < 0) goto fail;
        MachReloc mr;
        memset(&mr, 0, sizeof mr);
        mr.offset = ptrs[i].offset;
        mr.type = TMACH_RELOC_UNSIGNED;
        mr.symbol = si;
        mr.length = 3;
        vec_push(out->sections.data[ptrs[i].section].relocs, mr);
    }

    free(names);
    free(ptrs);
    return true;

fail:
    free(names);
    free(ptrs);
    return false;
}

bool arm64_macho_emit(const IrModule *m, MachObject *out, char *err, size_t errcap) {
    Arm64Code code;
    arm64_code_init(&code);
    bool ok = arm64_emit_module(m, &code);
    if (!ok) {
        set_err(err, errcap, "arm64 codegen failed");
    } else {
        ok = arm64_macho_build(m, &code, out, err, errcap);
    }
    arm64_code_free(&code);
    return ok;
}

bool arm64_macho_write(const IrModule *m, const char *path, char *err, size_t errcap) {
    MachObject obj;
    if (!arm64_macho_emit(m, &obj, err, errcap)) return false;
    return macho_write(path, &obj, err, errcap);
}
