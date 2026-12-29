// The own backend's assembler: x64.c's GAS text to an ELF64 object.
//
// The emitter writes GAS-style text: label definitions, instructions and the
// directives .text/.data/.bss/.section/.globl/.type/.size/.balign/.zero/.byte/
// .quad/.long/.ascii. Instructions are encoded by our own x86-64 encoder
// (compiler/x64asm.c); local label references are patched inside their section
// and every other reference becomes an ELF relocation; sections, symbols and
// relocations are written by compiler/elf.c. No external assembler runs.

#include "ownobj.h"

#include "elf.h"
#include "x64asm.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SECS 32

typedef struct {
    char *name;
    uint32_t type;
    uint64_t flags;
    uint64_t align;
    Buf data;
    uint64_t bss_len;
    bool nobits;
} OSec;

typedef struct {
    char *name;
    int sec; // -1 when undefined
    uint64_t off;
    uint64_t size;
    uint8_t type;
    uint8_t bind;
    bool defined;
    bool size_set;
    bool bind_set;
} OwnSym;

typedef struct {
    int sec;
    uint64_t at;
    char *label;
    bool is_call;
    uint32_t reloc_type; // 0 for a rel32 branch/reference, or R_X86_64_64
} OwnFix;

typedef struct {
    OSec secs[MAX_SECS];
    int nsecs;
    int cur;
    OwnSym *syms;
    int nsyms, capsyms;
    OwnFix *fix;
    int nfix, capfix;
    char err[256];
} OwnAsm;

static int set_err(OwnAsm *a, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static int set_err(OwnAsm *a, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(a->err, sizeof a->err, fmt, ap);
    va_end(ap);
    return -1;
}

static OSec *sec_at(OwnAsm *a, int i) { return &a->secs[i]; }

static uint64_t sec_off(OwnAsm *a, int i) {
    if (i < 0 || i >= a->nsecs) return 0;
    return a->secs[i].nobits ? a->secs[i].bss_len : (uint64_t)a->secs[i].data.len;
}

static bool sec_append(OwnAsm *a, int i, const void *bytes, size_t n) {
    if (i < 0 || i >= a->nsecs) return false;
    OSec *s = &a->secs[i];
    if (s->nobits) {
        s->bss_len += n;
        return true;
    }
    if (n) buf_add(&s->data, bytes, n);
    return true;
}

static bool sec_zero(OwnAsm *a, int i, uint64_t n) {
    if (i < 0 || i >= a->nsecs) return false;
    OSec *s = &a->secs[i];
    if (s->nobits) {
        s->bss_len += n;
        return true;
    }
    for (uint64_t k = 0; k < n; k++) buf_char(&s->data, 0);
    return true;
}

static bool sec_align(OwnAsm *a, int i, uint64_t align) {
    if (align < 2) return true;
    uint64_t off = sec_off(a, i);
    uint64_t pad = (align - off % align) % align;
    return sec_zero(a, i, pad);
}

static int sec_find(OwnAsm *a, const char *name) {
    for (int i = 0; i < a->nsecs; i++)
        if (strcmp(a->secs[i].name, name) == 0) return i;
    return -1;
}

static int sec_get(OwnAsm *a, const char *name, uint32_t type, uint64_t flags,
                   uint64_t align) {
    int i = sec_find(a, name);
    if (i >= 0) return i;
    if (a->nsecs >= MAX_SECS) return set_err(a, "too many sections");
    i = a->nsecs++;
    OSec *s = &a->secs[i];
    memset(s, 0, sizeof *s);
    s->name = strdup(name);
    s->type = type;
    s->flags = flags;
    s->align = align ? align : 1;
    s->nobits = type == TELF_SHT_NOBITS;
    buf_init(&s->data);
    return i;
}

static OwnSym *sym_find(OwnAsm *a, const char *name) {
    for (int i = 0; i < a->nsyms; i++)
        if (strcmp(a->syms[i].name, name) == 0) return &a->syms[i];
    return NULL;
}

static OwnSym *sym_get(OwnAsm *a, const char *name) {
    OwnSym *s = sym_find(a, name);
    if (s) return s;
    if (a->nsyms == a->capsyms) {
        a->capsyms = a->capsyms ? a->capsyms * 2 : 32;
        OwnSym *ns = realloc(a->syms, (size_t)a->capsyms * sizeof *ns);
        if (!ns) return NULL;
        a->syms = ns;
    }
    s = &a->syms[a->nsyms++];
    memset(s, 0, sizeof *s);
    s->name = strdup(name);
    s->sec = -1;
    s->type = TELF_STT_NOTYPE;
    s->bind = TELF_STB_LOCAL;
    return s;
}

static int fix_push(OwnAsm *a, int sec, uint64_t at, const char *label, bool is_call,
                    uint32_t reloc_type) {
    if (a->nfix == a->capfix) {
        a->capfix = a->capfix ? a->capfix * 2 : 32;
        OwnFix *nf = realloc(a->fix, (size_t)a->capfix * sizeof *nf);
        if (!nf) return set_err(a, "out of memory");
        a->fix = nf;
    }
    OwnFix *f = &a->fix[a->nfix++];
    f->sec = sec;
    f->at = at;
    f->label = strdup(label);
    f->is_call = is_call;
    f->reloc_type = reloc_type;
    if (!f->label) return set_err(a, "out of memory");
    return 0;
}

static char *trim(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
    return s;
}

static bool is_name_char(int c) {
    return isalnum(c) || c == '_' || c == '.' || c == '$';
}

static void put_u64_le(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static void put_u32_le(uint8_t *p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static int do_byte_list(OwnAsm *a, int sec, const char *rest, int lineno) {
    const char *p = rest;
    while (*p) {
        while (*p && (isspace((unsigned char)*p) || *p == ',')) p++;
        if (!*p) break;
        char *end = NULL;
        long v = strtol(p, &end, 0);
        if (end == p) return set_err(a, "line %d: bad .byte value '%s'", lineno, p);
        uint8_t b = (uint8_t)(v & 0xff);
        sec_append(a, sec, &b, 1);
        p = end;
    }
    return 0;
}

// Numeric .quad/.long/.word lists; a symbol in a .quad is a 64-bit relocation.
static int do_int_list(OwnAsm *a, int sec, const char *rest, int width, int lineno) {
    const char *p = rest;
    while (*p) {
        while (*p && (isspace((unsigned char)*p) || *p == ',')) p++;
        if (!*p) break;
        char *end = NULL;
        long long v = strtoll(p, &end, 0);
        if (end != p) {
            uint8_t b[8];
            put_u64_le(b, (uint64_t)v);
            sec_append(a, sec, b, (size_t)width);
            p = end;
            continue;
        }
        // A symbol operand fills `width` bytes with a relocation.
        char name[128];
        size_t n = 0;
        while (*p && !isspace((unsigned char)*p) && *p != ',' && n + 1 < sizeof name)
            name[n++] = *p++;
        name[n] = 0;
        if (width != 8)
            return set_err(a, "line %d: symbol %s in a %d-byte data word is not supported",
                           lineno, name, width);
        uint8_t zero8[8] = {0};
        uint64_t at = sec_off(a, sec);
        if (fix_push(a, sec, at, name, false, TELF_R_X86_64_64) < 0)
            return set_err(a, "%s", a->err);
        sec_append(a, sec, zero8, 8);
    }
    return 0;
}

static void split_operand(char *s, char **name, char **rest) {
    char *comma = strchr(s, ',');
    if (comma) {
        *comma = 0;
        *rest = comma + 1;
    } else {
        *rest = s + strlen(s);
    }
    *name = trim(s);
    *rest = trim(*rest);
}

static int do_directive(OwnAsm *a, char *line, int lineno) {
    char *p = line;
    while (*p && !isspace((unsigned char)*p)) p++;
    char dir[32];
    size_t dl = (size_t)(p - line);
    if (dl >= sizeof dir) return set_err(a, "line %d: directive name too long", lineno);
    memcpy(dir, line, dl);
    dir[dl] = 0;
    char *rest = trim(p);
    if (strcmp(dir, ".file") == 0) return 0;
    if (strcmp(dir, ".text") == 0) {
        a->cur = sec_get(a, ".text", TELF_SHT_PROGBITS,
                         TELF_SHF_ALLOC | TELF_SHF_EXECINSTR, 16);
        return 0;
    }
    if (strcmp(dir, ".data") == 0) {
        a->cur = sec_get(a, ".data", TELF_SHT_PROGBITS,
                         TELF_SHF_ALLOC | TELF_SHF_WRITE, 8);
        return 0;
    }
    if (strcmp(dir, ".bss") == 0) {
        a->cur = sec_get(a, ".bss", TELF_SHT_NOBITS, TELF_SHF_ALLOC | TELF_SHF_WRITE, 8);
        return 0;
    }
    if (strcmp(dir, ".section") == 0) {
        char name[128];
        size_t n = 0;
        while (rest[n] && !isspace((unsigned char)rest[n]) && rest[n] != ',' &&
               n + 1 < sizeof name) {
            name[n] = rest[n];
            n++;
        }
        name[n] = 0;
        // Flags in quotes ("a", "aw", "ax") and a type after '@'.
        uint64_t flags = TELF_SHF_ALLOC;
        uint32_t type = TELF_SHT_PROGBITS;
        const char *q = strchr(rest, '"');
        if (q) {
            flags = 0;
            for (const char *f = q + 1; *f && *f != '"'; f++) {
                if (*f == 'a') flags |= TELF_SHF_ALLOC;
                if (*f == 'w') flags |= TELF_SHF_WRITE;
                if (*f == 'x') flags |= TELF_SHF_EXECINSTR;
                if (*f == 'M' || *f == 'S') flags |= TELF_SHF_MERGE;
            }
        }
        const char *at = strchr(rest, '@');
        if (at && strstr(at, "nobits")) type = TELF_SHT_NOBITS;
        int s = sec_get(a, name, type, flags, 1);
        if (s < 0) return set_err(a, "%s", a->err);
        a->cur = s;
        return 0;
    }
    if (strcmp(dir, ".globl") == 0 || strcmp(dir, ".global") == 0) {
        if (!*rest) return set_err(a, "line %d: .globl needs a symbol", lineno);
        OwnSym *s = sym_get(a, rest);
        if (!s) return set_err(a, "out of memory");
        s->bind = TELF_STB_GLOBAL;
        s->bind_set = true;
        return 0;
    }
    if (strcmp(dir, ".type") == 0) {
        char *name, *ty;
        split_operand(rest, &name, &ty);
        OwnSym *s = sym_get(a, name);
        if (!s) return set_err(a, "out of memory");
        if (strcmp(ty, "@function") == 0) s->type = TELF_STT_FUNC;
        else if (strcmp(ty, "@object") == 0) s->type = TELF_STT_OBJECT;
        else if (strcmp(ty, "@notype") == 0) s->type = TELF_STT_NOTYPE;
        else return set_err(a, "line %d: unknown symbol type %s", lineno, ty);
        return 0;
    }
    if (strcmp(dir, ".size") == 0) {
        char *name, *expr;
        split_operand(rest, &name, &expr);
        OwnSym *s = sym_get(a, name);
        if (!s) return set_err(a, "out of memory");
        if (expr[0] == '.' && expr[1] == '-') {
            const char *other = trim(expr + 2);
            OwnSym *t = sym_find(a, other);
            if (!t || !t->defined || t->sec != a->cur)
                return set_err(a, "line %d: .size %s uses unknown label %s", lineno, name,
                               other);
            s->size = sec_off(a, a->cur) - t->off;
        } else {
            char *end = NULL;
            unsigned long long v = strtoull(expr, &end, 0);
            if (end == expr)
                return set_err(a, "line %d: .size %s has bad value '%s'", lineno, name, expr);
            s->size = v;
        }
        s->size_set = true;
        return 0;
    }
    if (strcmp(dir, ".balign") == 0 || strcmp(dir, ".align") == 0) {
        char *end = NULL;
        unsigned long long n = strtoull(rest, &end, 0);
        if (end == rest || n == 0)
            return set_err(a, "line %d: bad alignment '%s'", lineno, rest);
        OSec *sec = sec_at(a, a->cur);
        if (n > sec->align) sec->align = n;
        sec_align(a, a->cur, n);
        return 0;
    }
    if (strcmp(dir, ".zero") == 0 || strcmp(dir, ".space") == 0) {
        char *end = NULL;
        unsigned long long n = strtoull(rest, &end, 0);
        if (end == rest) return set_err(a, "line %d: .zero needs a size", lineno);
        sec_zero(a, a->cur, n);
        return 0;
    }
    if (strcmp(dir, ".byte") == 0) return do_byte_list(a, a->cur, rest, lineno);
    if (strcmp(dir, ".long") == 0) return do_int_list(a, a->cur, rest, 4, lineno);
    if (strcmp(dir, ".quad") == 0) return do_int_list(a, a->cur, rest, 8, lineno);
    if (strcmp(dir, ".word") == 0) return do_int_list(a, a->cur, rest, 2, lineno);
    if (strcmp(dir, ".ascii") == 0 || strcmp(dir, ".asciz") == 0 ||
        strcmp(dir, ".string") == 0) {
        size_t n = strlen(rest);
        if (n < 2 || rest[0] != '"')
            return set_err(a, "line %d: bad string directive", lineno);
        for (size_t i = 1; i < n && rest[i] != '"'; i++) {
            char c = rest[i];
            if (c == '\\' && i + 1 < n) {
                i++;
                switch (rest[i]) {
                case 'n': c = '\n'; break;
                case 't': c = '\t'; break;
                case 'r': c = '\r'; break;
                case '0': c = 0; break;
                case '\\': c = '\\'; break;
                case '"': c = '"'; break;
                default: c = rest[i]; break;
                }
            }
            sec_append(a, a->cur, &c, 1);
        }
        if (strcmp(dir, ".ascii") != 0) {
            char z = 0;
            sec_append(a, a->cur, &z, 1);
        }
        return 0;
    }
    return set_err(a, "line %d: unknown directive %s", lineno, dir);
}

bool own_assemble(const char *text, ElfObject *out, char *err, size_t errcap) {
    OwnAsm a;
    memset(&a, 0, sizeof a);
    a.cur = sec_get(&a, ".text", TELF_SHT_PROGBITS, TELF_SHF_ALLOC | TELF_SHF_EXECINSTR, 16);
    sec_get(&a, ".rodata", TELF_SHT_PROGBITS, TELF_SHF_ALLOC, 8);
    sec_get(&a, ".data", TELF_SHT_PROGBITS, TELF_SHF_ALLOC | TELF_SHF_WRITE, 8);
    sec_get(&a, ".bss", TELF_SHT_NOBITS, TELF_SHF_ALLOC | TELF_SHF_WRITE, 8);

    const char *p = text;
    int lineno = 0;
    while (*p) {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        char *line = malloc(len + 1);
        if (!line) {
            snprintf(err, errcap, "out of memory");
            return false;
        }
        memcpy(line, p, len);
        line[len] = 0;
        p = eol ? eol + 1 : p + len;
        lineno++;
        if (len && line[len - 1] == '\r') line[len - 1] = 0;
        char *s = trim(line);
        char *hash = strchr(s, '#');
        if (hash) {
            *hash = 0;
            s = trim(s);
        }
        if (!*s) {
            free(line);
            continue;
        }
        // A label definition may share the line with an instruction; a label
        // may itself start with '.', so it is recognised before a directive.
        char *colon = NULL;
        for (char *q = s; *q; q++) {
            if (*q == ':') {
                colon = q;
                break;
            }
            if (!is_name_char((unsigned char)*q)) break;
        }
        if (colon && colon != s) {
            char saved = *colon;
            *colon = 0;
            char *name = trim(s);
            if (!*name) {
                *colon = saved;
            } else {
                OwnSym *sy = sym_get(&a, name);
                if (!sy) {
                    snprintf(err, errcap, "out of memory");
                    free(line);
                    return false;
                }
                if (sy->defined) {
                    snprintf(err, errcap, "line %d: duplicate label %s", lineno, name);
                    free(line);
                    return false;
                }
                sy->defined = true;
                sy->sec = a.cur;
                sy->off = sec_off(&a, a.cur);
                *colon = saved;
                s = trim(colon + 1);
                if (!*s) {
                    free(line);
                    continue;
                }
            }
        } else if (s[0] == '.') {
            if (do_directive(&a, s, lineno) < 0) {
                snprintf(err, errcap, "%s", a.err);
                free(line);
                return false;
            }
            free(line);
            continue;
        }
        X64Insn insn;
        char perr[256] = "";
        if (!x64_parse_insn_line(s, &insn, perr, sizeof perr)) {
            snprintf(err, errcap, "line %d: %s", lineno, perr);
            free(line);
            return false;
        }
        X64Code tc;
        x64_code_init(&tc);
        if (!x64_code_emit(&tc, &insn)) {
            snprintf(err, errcap, "line %d: %s", lineno, tc.err);
            x64_code_free(&tc);
            free(line);
            return false;
        }
        uint64_t base = sec_off(&a, a.cur);
        for (size_t i = 0; i < tc.nfixups; i++) {
            if (fix_push(&a, a.cur, base + tc.fixups[i].at, tc.fixups[i].name,
                         insn.op == X64_CALL, 0) < 0) {
                snprintf(err, errcap, "%s", a.err);
                x64_code_free(&tc);
                free(line);
                return false;
            }
        }
        if (tc.len) sec_append(&a, a.cur, tc.data, tc.len);
        x64_code_free(&tc);
        free(line);
    }

    // The note section is always present so the linked stack is non-executable.
    sec_get(&a, ".note.GNU-stack", TELF_SHT_PROGBITS, 0, 1);

    // Resolve fixups: local labels inside their own section are patched here;
    // anything else becomes an ELF relocation against its symbol.
    for (int i = 0; i < a.nfix; i++) {
        OwnFix *f = &a.fix[i];
        OwnSym *sy = sym_get(&a, f->label);
        if (!sy) {
            snprintf(err, errcap, "out of memory");
            return false;
        }
        if (!sy->defined && !sy->bind_set) sy->bind = TELF_STB_GLOBAL;
        if (f->reloc_type != 0) continue; // data relocations stay relocations
        if (sy->defined && sy->sec == f->sec) {
            OSec *sec = sec_at(&a, f->sec);
            if (sec->nobits || f->at + 4 > (uint64_t)sec->data.len) {
                snprintf(err, errcap, "fixup outside section %s", sec->name);
                return false;
            }
            uint64_t delta = sy->off - (f->at + 4);
            put_u32_le((uint8_t *)sec->data.data + f->at, (uint32_t)(int32_t)(int64_t)delta);
        }
    }

    ElfObject obj;
    memset(&obj, 0, sizeof obj);
    for (int i = 0; i < a.nsecs; i++) {
        OSec *os = &a.secs[i];
        ElfSection es;
        memset(&es, 0, sizeof es);
        es.name = os->name;
        es.type = os->type;
        es.flags = os->flags;
        es.align = os->align;
        if (os->nobits) {
            es.size = os->bss_len;
            buf_init(&es.data);
        } else {
            es.data = os->data;
        }
        vec_push(obj.sections, es);
    }

    for (int i = 0; i < a.nsyms; i++) {
        OwnSym *sy = &a.syms[i];
        ElfSymbol y;
        memset(&y, 0, sizeof y);
        y.name = sy->name;
        y.section = sy->defined ? sy->sec : TELF_SHN_UNDEF;
        y.value = sy->off;
        y.size = sy->size;
        y.type = sy->defined ? sy->type : TELF_STT_NOTYPE;
        y.bind = sy->bind;
        y.visibility = TELF_STV_DEFAULT;
        vec_push(obj.symbols, y);
    }
    for (int i = 0; i < a.nfix; i++) {
        OwnFix *f = &a.fix[i];
        OwnSym *sy = sym_find(&a, f->label);
        if (!sy) continue;
        if (f->reloc_type == 0 && sy->defined && sy->sec == f->sec) continue;
        ElfReloc r;
        memset(&r, 0, sizeof r);
        r.section = f->sec;
        r.offset = f->at;
        r.symbol = f->label;
        r.type = f->reloc_type ? f->reloc_type : (f->is_call ? TELF_R_X86_64_PLT32
                                                               : TELF_R_X86_64_PC32);
        r.addend = f->reloc_type ? 0 : -4;
        vec_push(obj.relocs, r);
    }
    if (out) *out = obj;
    return true;
}

bool own_assemble_object(const char *text, const char *obj_path, char *err, size_t errcap) {
    ElfObject obj;
    memset(&obj, 0, sizeof obj);
    if (!own_assemble(text, &obj, err, errcap)) return false;
    char werr[256] = "";
    if (!elf_write(obj_path, &obj, werr, sizeof werr)) {
        snprintf(err, errcap, "%s", werr);
        return false;
    }
    return true;
}
