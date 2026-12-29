// ELF64 relocatable object writer. See compiler/elf.h for the model.

#include "elf.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char *name;
    uint32_t type;
    uint64_t flags;
    uint64_t align;
    uint8_t *data;
    size_t len;
    size_t cap;
    int sym;  // section-symbol handle
} ElfSec;

typedef struct {
    char *name;
    int sec;  // 0 for undefined
    uint64_t value;
    uint64_t size;
    int bind;
    int type;
} ElfSym;

typedef struct {
    int sec;
    uint64_t offset;
    int sym;
    uint32_t type;
    int64_t addend;
} ElfRel;

struct ElfObj {
    ElfSec *secs;  // index 0 is the null section placeholder
    int nsec;
    int capsec;
    ElfSym *syms;  // index 0 is the null symbol placeholder
    int nsym;
    int capsym;
    ElfRel *rels;
    int nrel;
    int caprel;
    char err[256];
};

static int set_err(ElfObj *o, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(o->err, sizeof o->err, fmt, ap);
    va_end(ap);
    return -1;
}

ElfObj *elf_new(void) {
    ElfObj *o = calloc(1, sizeof *o);
    if (!o) return NULL;
    o->capsec = 8;
    o->secs = calloc((size_t)o->capsec, sizeof *o->secs);
    o->capsym = 32;
    o->syms = calloc((size_t)o->capsym, sizeof *o->syms);
    if (!o->secs || !o->syms) {
        free(o->secs);
        free(o->syms);
        free(o);
        return NULL;
    }
    o->nsec = 1;
    o->nsym = 1;
    return o;
}

void elf_free(ElfObj *o) {
    if (!o) return;
    for (int i = 0; i < o->nsec; i++) {
        free(o->secs[i].name);
        free(o->secs[i].data);
    }
    for (int i = 0; i < o->nsym; i++) free(o->syms[i].name);
    free(o->secs);
    free(o->syms);
    free(o->rels);
    free(o);
}

const char *elf_error(const ElfObj *o) { return o && o->err[0] ? o->err : NULL; }

static char *dup_str(const char *s) {
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static int push_sym(ElfObj *o, const char *name, int sec, uint64_t value,
                    uint64_t size, int bind, int type) {
    if (o->nsym == o->capsym) {
        int cap = o->capsym * 2;
        ElfSym *ns = realloc(o->syms, (size_t)cap * sizeof *ns);
        if (!ns) return set_err(o, "out of memory adding symbol");
        o->syms = ns;
        o->capsym = cap;
    }
    char *copy = dup_str(name ? name : "");
    if (!copy) return set_err(o, "out of memory adding symbol");
    int h = o->nsym++;
    o->syms[h] = (ElfSym){copy, sec, value, size, bind, type};
    return h;
}

int elf_add_section(ElfObj *o, const char *name, uint32_t type, uint64_t flags,
                    uint64_t align) {
    if (!o || !name) return -1;
    if (o->nsec == o->capsec) {
        int cap = o->capsec * 2;
        ElfSec *ns = realloc(o->secs, (size_t)cap * sizeof *ns);
        if (!ns) return set_err(o, "out of memory adding section");
        o->secs = ns;
        o->capsec = cap;
    }
    char *copy = dup_str(name);
    if (!copy) return set_err(o, "out of memory adding section");
    int idx = o->nsec++;
    memset(&o->secs[idx], 0, sizeof o->secs[idx]);
    o->secs[idx].name = copy;
    o->secs[idx].type = type;
    o->secs[idx].flags = flags;
    o->secs[idx].align = align ? align : 1;
    o->secs[idx].sym = -1;
    int sym = push_sym(o, "", idx, 0, 0, ELF_LOCAL, ELF_SECTION);
    if (sym < 0) return -1;
    o->secs[idx].sym = sym;
    return idx;
}

static int add_bytes_section(ElfObj *o, const char *name, const void *bytes,
                             size_t len, uint64_t flags, uint64_t align) {
    int s = elf_add_section(o, name, ELF_SHT_PROGBITS, flags, align);
    if (s < 0) return -1;
    if (len && elf_append(o, s, bytes, len) == UINT64_MAX) return -1;
    return s;
}

int elf_add_text(ElfObj *o, const char *name, const void *bytes, size_t len) {
    return add_bytes_section(o, name, bytes, len,
                             ELF_SHF_ALLOC | ELF_SHF_EXECINSTR, 16);
}

int elf_add_rodata(ElfObj *o, const char *name, const void *bytes, size_t len) {
    return add_bytes_section(o, name, bytes, len, ELF_SHF_ALLOC, 8);
}

int elf_add_data(ElfObj *o, const char *name, const void *bytes, size_t len) {
    return add_bytes_section(o, name, bytes, len, ELF_SHF_ALLOC | ELF_SHF_WRITE, 8);
}

int elf_add_bss(ElfObj *o, const char *name, size_t size, uint64_t align) {
    int s = elf_add_section(o, name, ELF_SHT_NOBITS,
                            ELF_SHF_ALLOC | ELF_SHF_WRITE, align ? align : 8);
    if (s < 0) return -1;
    if (size && elf_reserve(o, s, size) == UINT64_MAX) return -1;
    return s;
}

int elf_gnu_stack(ElfObj *o) {
    return elf_add_section(o, ".note.GNU-stack", ELF_SHT_PROGBITS, 0, 1);
}

static int sec_ok(const ElfObj *o, int sec) {
    return o && sec > 0 && sec < o->nsec;
}

uint64_t elf_section_size(const ElfObj *o, int sec) {
    if (!sec_ok(o, sec)) return 0;
    return o->secs[sec].len;
}

static uint64_t grow(ElfObj *o, int sec, size_t add) {
    ElfSec *s = &o->secs[sec];
    if (s->len + add > s->cap) {
        size_t cap = s->cap ? s->cap : 64;
        while (cap < s->len + add) cap *= 2;
        uint8_t *nd = realloc(s->data, cap);
        if (!nd) {
            set_err(o, "out of memory growing section %s", s->name);
            return UINT64_MAX;
        }
        s->data = nd;
        s->cap = cap;
    }
    return 0;
}

uint64_t elf_append(ElfObj *o, int sec, const void *bytes, size_t len) {
    if (!sec_ok(o, sec)) {
        if (o) set_err(o, "invalid section %d", sec);
        return UINT64_MAX;
    }
    ElfSec *s = &o->secs[sec];
    if (s->type == ELF_SHT_NOBITS) {
        if (o) set_err(o, "cannot append bytes to NOBITS section %s", s->name);
        return UINT64_MAX;
    }
    uint64_t at = s->len;
    if (!len) return at;
    if (grow(o, sec, len) == UINT64_MAX) return UINT64_MAX;
    if (bytes)
        memcpy(s->data + s->len, bytes, len);
    else
        memset(s->data + s->len, 0, len);
    s->len += len;
    return at;
}

uint64_t elf_reserve(ElfObj *o, int sec, size_t len) {
    if (!sec_ok(o, sec)) {
        if (o) set_err(o, "invalid section %d", sec);
        return UINT64_MAX;
    }
    ElfSec *s = &o->secs[sec];
    uint64_t at = s->len;
    if (s->type == ELF_SHT_NOBITS) {
        s->len += len;
        return at;
    }
    if (grow(o, sec, len) == UINT64_MAX) return UINT64_MAX;
    memset(s->data + s->len, 0, len);
    s->len += len;
    return at;
}

uint64_t elf_align(ElfObj *o, int sec, uint64_t align) {
    if (!sec_ok(o, sec)) {
        if (o) set_err(o, "invalid section %d", sec);
        return UINT64_MAX;
    }
    if (align <= 1) return o->secs[sec].len;
    uint64_t len = o->secs[sec].len;
    uint64_t pad = (align - (len % align)) % align;
    if (!pad) return len;
    if (elf_reserve(o, sec, (size_t)pad) == UINT64_MAX) return UINT64_MAX;
    return o->secs[sec].len;
}

int elf_define_sym(ElfObj *o, int sec, const char *name, uint64_t offset,
                   uint64_t size, ElfBind bind, ElfType type) {
    if (!sec_ok(o, sec)) return set_err(o, "symbol %s: invalid section %d",
                                        name ? name : "", sec);
    ElfSec *s = &o->secs[sec];
    if (offset > s->len || size > s->len - offset)
        return set_err(o, "symbol %s: range [%llu,%llu) outside section %s",
                       name ? name : "", (unsigned long long)offset,
                       (unsigned long long)(offset + size), s->name);
    if ((!name || !name[0]) && type != ELF_SECTION)
        return set_err(o, "symbol in section %s has no name", s->name);
    return push_sym(o, name, sec, offset, size, bind, type);
}

int elf_undef_sym(ElfObj *o, const char *name, ElfBind bind, ElfType type) {
    if (!name || !name[0]) return set_err(o, "undefined symbol has no name");
    return push_sym(o, name, 0, 0, 0, bind, type);
}

int elf_section_sym(ElfObj *o, int sec) {
    if (!sec_ok(o, sec)) {
        set_err(o, "invalid section %d", sec);
        return -1;
    }
    return o->secs[sec].sym;
}

int elf_reloc(ElfObj *o, int sec, uint64_t offset, int sym, uint32_t type,
              int64_t addend) {
    if (!sec_ok(o, sec)) return set_err(o, "relocation in invalid section %d", sec);
    ElfSec *s = &o->secs[sec];
    if (s->type == ELF_SHT_NOBITS)
        return set_err(o, "relocation in NOBITS section %s", s->name);
    uint64_t width = 0;
    switch (type) {
        case ELF_R_X86_64_64: width = 8; break;
        case ELF_R_X86_64_PC32:
        case ELF_R_X86_64_PLT32:
        case ELF_R_X86_64_GOTPCREL:
        case ELF_R_X86_64_32:
        case ELF_R_X86_64_32S:
        case ELF_R_X86_64_GOTPCRELX:
        case ELF_R_X86_64_REX_GOTPCRELX: width = 4; break;
        default:
            return set_err(o, "unsupported relocation type %u", type);
    }
    if (sym <= 0 || sym >= o->nsym)
        return set_err(o, "relocation references invalid symbol %d", sym);
    if (offset > s->len || width > s->len - offset)
        return set_err(o, "relocation at %llu exceeds section %s (%zu bytes)",
                       (unsigned long long)offset, s->name, s->len);
    if (o->nrel == o->caprel) {
        int cap = o->caprel ? o->caprel * 2 : 16;
        ElfRel *nr = realloc(o->rels, (size_t)cap * sizeof *nr);
        if (!nr) return set_err(o, "out of memory adding relocation");
        o->rels = nr;
        o->caprel = cap;
    }
    o->rels[o->nrel++] = (ElfRel){sec, offset, sym, type, addend};
    return 0;
}

// ---- string table with suffix-free dedup ---------------------------------

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
    size_t *slots;  // offset + 1, 0 means empty
    size_t nslots;
    size_t count;
} StrTab;

static void strtab_free(StrTab *t) {
    free(t->data);
    free(t->slots);
    memset(t, 0, sizeof *t);
}

static int strtab_init(StrTab *t) {
    memset(t, 0, sizeof *t);
    t->cap = 64;
    t->data = malloc(t->cap);
    t->nslots = 64;
    t->slots = calloc(t->nslots, sizeof *t->slots);
    if (!t->data || !t->slots) {
        strtab_free(t);
        return -1;
    }
    t->data[0] = 0;
    t->len = 1;
    return 0;
}

static size_t strtab_hash(const char *s) {
    size_t h = 1469598103934665603ull;
    for (; *s; s++) {
        h ^= (unsigned char)*s;
        h *= 1099511628211ull;
    }
    return h;
}

static int strtab_grow_slots(StrTab *t) {
    size_t n = t->nslots * 2;
    size_t *ns = calloc(n, sizeof *ns);
    if (!ns) return -1;
    for (size_t i = 0; i < t->nslots; i++) {
        size_t off = t->slots[i];
        if (!off) continue;
        const char *s = (const char *)t->data + (off - 1);
        size_t j = strtab_hash(s) & (n - 1);
        while (ns[j]) j = (j + 1) & (n - 1);
        ns[j] = off;
    }
    free(t->slots);
    t->slots = ns;
    t->nslots = n;
    return 0;
}

static int strtab_grow_data(StrTab *t, size_t need) {
    if (t->len + need <= t->cap) return 0;
    size_t cap = t->cap;
    while (cap < t->len + need) cap *= 2;
    uint8_t *nd = realloc(t->data, cap);
    if (!nd) return -1;
    t->data = nd;
    t->cap = cap;
    return 0;
}

// Adds s and returns its offset, or UINT64_MAX on OOM.
static uint64_t strtab_add(StrTab *t, const char *s) {
    if (!s || !s[0]) return 0;
    if ((t->count + 1) * 4 > t->nslots * 3) {
        if (strtab_grow_slots(t) < 0) return UINT64_MAX;
    }
    size_t mask = t->nslots - 1;
    size_t j = strtab_hash(s) & mask;
    while (t->slots[j]) {
        size_t off = t->slots[j] - 1;
        if (strcmp((const char *)t->data + off, s) == 0) return off;
        j = (j + 1) & mask;
    }
    size_t slen = strlen(s) + 1;
    if (strtab_grow_data(t, slen) < 0) return UINT64_MAX;
    size_t off = t->len;
    memcpy(t->data + off, s, slen);
    t->len += slen;
    t->slots[j] = off + 1;
    t->count++;
    return off;
}

// ---- byte output ----------------------------------------------------------

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} Buf;

static int buf_room(Buf *b, size_t add) {
    if (b->len + add <= b->cap) return 0;
    size_t cap = b->cap ? b->cap : 256;
    while (cap < b->len + add) cap *= 2;
    uint8_t *nd = realloc(b->data, cap);
    if (!nd) return -1;
    b->data = nd;
    b->cap = cap;
    return 0;
}

static int buf_put(Buf *b, const void *p, size_t n) {
    if (!n) return 0;
    if (buf_room(b, n) < 0) return -1;
    if (p)
        memcpy(b->data + b->len, p, n);
    else
        memset(b->data + b->len, 0, n);
    b->len += n;
    return 0;
}

static int buf_align(Buf *b, uint64_t align) {
    if (align <= 1) return 0;
    size_t pad = (size_t)((align - (b->len % align)) % align);
    return buf_put(b, NULL, pad);
}

static void put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static void put64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
}

typedef struct {
    uint64_t name_off;
    uint32_t type;
    uint64_t flags;
    uint64_t offset;
    uint64_t size;
    uint32_t link;
    uint32_t info;
    uint64_t align;
    uint64_t entsize;
} Shdr;

uint8_t *elf_build(const ElfObj *obj, size_t *len_out) {
    if (!obj) return NULL;
    const ElfObj *o = obj;
    int nsec = o->nsec;
    int nuser = nsec - 1;

    int *rela_idx = calloc((size_t)nsec, sizeof *rela_idx);
    if (!rela_idx) return NULL;
    for (int i = 0; i < nsec; i++) rela_idx[i] = -1;
    int nrela = 0;
    for (int s = 1; s < nsec; s++) {
        for (int r = 0; r < o->nrel; r++) {
            if (o->rels[r].sec == s) {
                rela_idx[s] = 1 + nuser + nrela++;
                break;
            }
        }
    }
    int symtab_idx = 1 + nuser + nrela;
    int strtab_idx = symtab_idx + 1;
    int shstrtab_idx = symtab_idx + 2;
    int total_secs = shstrtab_idx + 1;

    // Final symbol order: null, section symbols, other locals, then non-locals.
    int nsym = o->nsym;
    int *at = calloc((size_t)nsym, sizeof *at);
    uint64_t *mapped = calloc((size_t)nsym, sizeof *mapped);
    Shdr *shdrs = calloc((size_t)total_secs, sizeof *shdrs);
    size_t *sym_name_off = calloc((size_t)nsym, sizeof *sym_name_off);
    size_t *sec_name_off = NULL;
    uint8_t *symtab_bytes = NULL;
    uint8_t *rela_bytes = NULL;
    uint8_t *out_bytes = NULL;
    int *rel_count = NULL;
    uint64_t *rel_base = NULL;
    StrTab strtab = {0}, shstrtab = {0};
    if (!at || !mapped || !shdrs || !sym_name_off) goto oom;

    int pos = 1;
    for (int s = 1; s < nsec; s++) {
        int h = o->secs[s].sym;
        if (h > 0) {
            at[pos] = h;
            mapped[h] = (uint64_t)pos;
            pos++;
        }
    }
    for (int i = 1; i < nsym; i++) {
        if (o->syms[i].bind != ELF_LOCAL || o->syms[i].type == ELF_SECTION)
            continue;
        at[pos] = i;
        mapped[i] = (uint64_t)pos;
        pos++;
    }
    int first_global = pos;
    for (int i = 1; i < nsym; i++) {
        if (o->syms[i].bind == ELF_LOCAL) continue;
        at[pos] = i;
        mapped[i] = (uint64_t)pos;
        pos++;
    }
    int total_syms = pos;

    if (strtab_init(&strtab) < 0 || strtab_init(&shstrtab) < 0) goto oom;
    for (int p = 1; p < total_syms; p++) {
        int i = at[p];
        uint64_t off = strtab_add(&strtab, o->syms[i].name);
        if (off == UINT64_MAX) goto oom;
        sym_name_off[i] = (size_t)off;
    }

    sec_name_off = calloc((size_t)total_secs, sizeof *sec_name_off);
    if (!sec_name_off) goto oom;
    for (int s = 1; s < nsec; s++) {
        uint64_t off = strtab_add(&shstrtab, o->secs[s].name);
        if (off == UINT64_MAX) goto oom;
        sec_name_off[s] = (size_t)off;
    }
    // .rela.<section> names in the same order the rela sections take.
    {
        int step = 0;
        for (int s = 1; s < nsec; s++) {
            if (rela_idx[s] < 0) continue;
            char *name = malloc(strlen(o->secs[s].name) + 6);
            if (!name) goto oom;
            strcpy(name, ".rela");
            strcat(name, o->secs[s].name);
            uint64_t off = strtab_add(&shstrtab, name);
            free(name);
            if (off == UINT64_MAX) goto oom;
            sec_name_off[1 + nuser + step] = (size_t)off;
            step++;
        }
    }
    {
        struct {
            int idx;
            const char *name;
        } fixed[] = {
            {symtab_idx, ".symtab"},
            {strtab_idx, ".strtab"},
            {shstrtab_idx, ".shstrtab"},
        };
        for (int i = 0; i < 3; i++) {
            uint64_t off = strtab_add(&shstrtab, fixed[i].name);
            if (off == UINT64_MAX) goto oom;
            sec_name_off[fixed[i].idx] = (size_t)off;
        }
    }

    size_t symtab_size = (size_t)total_syms * 24;
    symtab_bytes = calloc(1, symtab_size);
    if (!symtab_bytes) goto oom;
    for (int p = 1; p < total_syms; p++) {
        int i = at[p];
        const ElfSym *sym = &o->syms[i];
        uint8_t *e = symtab_bytes + (size_t)p * 24;
        put32(e + 0, (uint32_t)sym_name_off[i]);
        e[4] = (uint8_t)((sym->bind << 4) | sym->type);
        e[5] = 0;
        put16(e + 6, (uint16_t)(sym->sec ? sym->sec : 0));
        put64(e + 8, sym->sec ? sym->value : 0);
        put64(e + 16, sym->size);
    }

    // Relocation tables per section, laid out in target-section order.
    rel_count = calloc((size_t)nsec, sizeof *rel_count);
    rel_base = calloc((size_t)nsec, sizeof *rel_base);
    if (!rel_count || !rel_base) goto oom;
    for (int r = 0; r < o->nrel; r++) rel_count[o->rels[r].sec]++;
    size_t rela_total = (size_t)o->nrel * 24;
    rela_bytes = calloc(1, rela_total ? rela_total : 1);
    if (!rela_bytes) goto oom;
    {
        uint64_t off = 0;
        for (int s = 1; s < nsec; s++) {
            rel_base[s] = off;
            off += (uint64_t)rel_count[s] * 24;
        }
    }
    {
        int *rel_fill = calloc((size_t)nsec, sizeof *rel_fill);
        if (!rel_fill) goto oom;
        for (int r = 0; r < o->nrel; r++) {
            const ElfRel *rel = &o->rels[r];
            uint8_t *e = rela_bytes + rel_base[rel->sec] +
                         (size_t)rel_fill[rel->sec] * 24;
            rel_fill[rel->sec]++;
            put64(e + 0, rel->offset);
            uint64_t info = (mapped[rel->sym] << 32) | rel->type;
            put64(e + 8, info);
            put64(e + 16, (uint64_t)rel->addend);
        }
        free(rel_fill);
    }
    // rel_count is no longer needed once the rela sizes are computed below;
    // free both at the end of the function like the other scratch arrays.

    // Lay the sections out in index order.
    Buf out = {0};
    if (buf_put(&out, NULL, 64) < 0) goto oom;  // ELF header placeholder

    for (int s = 1; s < nsec; s++) {
        Shdr *h = &shdrs[s];
        h->name_off = sec_name_off[s];
        h->type = o->secs[s].type;
        h->flags = o->secs[s].flags;
        h->align = o->secs[s].align;
        h->size = o->secs[s].len;
        h->entsize = 0;
        if (buf_align(&out, h->align) < 0) goto oom;
        h->offset = out.len;
        if (h->type != ELF_SHT_NOBITS) {
            if (buf_put(&out, o->secs[s].data, (size_t)h->size) < 0) goto oom;
        }
    }
    for (int s = 1; s < nsec; s++) {
        int ri = rela_idx[s];
        if (ri < 0) continue;
        Shdr *h = &shdrs[ri];
        h->name_off = sec_name_off[ri];
        h->type = ELF_SHT_RELA;
        h->flags = ELF_SHF_INFO_LINK;
        h->align = 8;
        h->entsize = 24;
        h->link = (uint32_t)symtab_idx;
        h->info = (uint32_t)s;
        int count = 0;
        for (int r = 0; r < o->nrel; r++)
            if (o->rels[r].sec == s) count++;
        h->size = (size_t)count * 24;
        if (buf_align(&out, h->align) < 0) goto oom;
        h->offset = out.len;
        if (buf_put(&out, rela_bytes + rel_base[s], (size_t)h->size) < 0) goto oom;
    }
    {
        Shdr *h = &shdrs[symtab_idx];
        h->name_off = sec_name_off[symtab_idx];
        h->type = ELF_SHT_SYMTAB;
        h->align = 8;
        h->entsize = 24;
        h->link = (uint32_t)strtab_idx;
        h->info = (uint32_t)first_global;
        h->size = symtab_size;
        if (buf_align(&out, 8) < 0) goto oom;
        h->offset = out.len;
        if (buf_put(&out, symtab_bytes, symtab_size) < 0) goto oom;
    }
    {
        Shdr *h = &shdrs[strtab_idx];
        h->name_off = sec_name_off[strtab_idx];
        h->type = ELF_SHT_STRTAB;
        h->align = 1;
        h->size = strtab.len;
        h->offset = out.len;
        if (buf_put(&out, strtab.data, strtab.len) < 0) goto oom;
    }
    {
        Shdr *h = &shdrs[shstrtab_idx];
        h->name_off = sec_name_off[shstrtab_idx];
        h->type = ELF_SHT_STRTAB;
        h->align = 1;
        h->size = shstrtab.len;
        h->offset = out.len;
        if (buf_put(&out, shstrtab.data, shstrtab.len) < 0) goto oom;
    }

    if (buf_align(&out, 8) < 0) goto oom;
    size_t shoff = out.len;
    uint8_t *shbuf = calloc((size_t)total_secs, 64);
    if (!shbuf) goto oom;
    for (int s = 1; s < total_secs; s++) {
        uint8_t *e = shbuf + (size_t)s * 64;
        const Shdr *h = &shdrs[s];
        put32(e + 0, (uint32_t)h->name_off);
        put32(e + 4, h->type);
        put64(e + 8, h->flags);
        put64(e + 16, 0);  // sh_addr
        put64(e + 24, h->offset);
        put64(e + 32, h->size);
        put32(e + 40, h->link);
        put32(e + 44, h->info);
        put64(e + 48, h->align);
        put64(e + 56, h->entsize);
    }
    if (buf_put(&out, shbuf, (size_t)total_secs * 64) < 0) {
        free(shbuf);
        goto oom;
    }
    free(shbuf);

    uint8_t *eh = out.data;
    memset(eh, 0, 64);
    eh[0] = 0x7f;
    eh[1] = 'E';
    eh[2] = 'L';
    eh[3] = 'F';
    eh[4] = 2;  // ELFCLASS64
    eh[5] = 1;  // ELFDATA2LSB
    eh[6] = 1;  // EV_CURRENT
    put16(eh + 16, 1);   // ET_REL
    put16(eh + 18, 62);  // EM_X86_64
    put32(eh + 20, 1);   // EV_CURRENT
    put64(eh + 40, (uint64_t)shoff);
    put16(eh + 52, 64);  // e_ehsize
    put16(eh + 58, 64);  // e_shentsize
    put16(eh + 60, (uint16_t)total_secs);
    put16(eh + 62, (uint16_t)shstrtab_idx);

    out_bytes = out.data;
    if (len_out) *len_out = out.len;

    free(rela_idx);
    free(rel_base);
    free(rel_count);
    free(at);
    free(mapped);
    free(shdrs);
    free(sym_name_off);
    free(sec_name_off);
    free(symtab_bytes);
    free(rela_bytes);
    strtab_free(&strtab);
    strtab_free(&shstrtab);
    return out_bytes;

oom:
    free(rela_idx);
    free(rel_base);
    free(rel_count);
    free(at);
    free(mapped);
    free(shdrs);
    free(sym_name_off);
    free(sec_name_off);
    free(symtab_bytes);
    free(rela_bytes);
    free(out_bytes);
    strtab_free(&strtab);
    strtab_free(&shstrtab);
    return NULL;
}

int elf_write(const ElfObj *o, const char *path) {
    size_t len = 0;
    uint8_t *bytes = elf_build(o, &len);
    if (!bytes) return -1;
    FILE *f = fopen(path, "wb");
    if (!f) {
        free(bytes);
        return -1;
    }
    int ok = fwrite(bytes, 1, len, f) == len && fclose(f) == 0;
    free(bytes);
    return ok ? 0 : -1;
}
