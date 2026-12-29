// Fixture for the ELF64 writer (compiler/elf.c).
//
//   elf_writer_test bad
//   elf_writer_test write <object.o> <manifest.txt>
//
// Builds one relocatable object holding two text functions, a string, a
// pointer table, data, bss, a weak symbol and relocations of every kind the
// own backend emits. The manifest names what was intended; tests/elf-writer.sh
// links the object with ld.lld and runs it against a C twin, and
// tests/elf-crosscheck.py compares the manifest with readelf.

#include "../compiler/elf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const unsigned char TEXT[] = {
    // add: mov eax, edi; add eax, esi; ret          offset 0, size 5
    0x89, 0xf8, 0x01, 0xf0, 0xc3,
    // main                                       offset 5, size 42
    0x48, 0x83, 0xec, 0x08,              // sub rsp, 8
    0xbf, 0x02, 0x00, 0x00, 0x00,        // mov edi, 2
    0xbe, 0x03, 0x00, 0x00, 0x00,        // mov esi, 3
    0xe8, 0x00, 0x00, 0x00, 0x00,        // call add        (PLT32 at 20)
    0x48, 0x8b, 0x3d, 0x00, 0x00, 0x00, 0x00,  // mov rdi, [rip+elf_msg_ptr] (PC32 at 27)
    0x89, 0xc6,                          // mov esi, eax
    0x31, 0xc0,                          // xor eax, eax
    0xe8, 0x00, 0x00, 0x00, 0x00,        // call printf     (PLT32 at 36)
    0x31, 0xc0,                          // xor eax, eax
    0x48, 0x83, 0xc4, 0x08,              // add rsp, 8
    0xc3,                                // ret
    // elf_weak_hook: mov eax, 42; ret            offset 47, size 6
    0xb8, 0x2a, 0x00, 0x00, 0x00, 0xc3,
    // elf_answer_addr: mov rax, [rip+GOT]; ret   offset 53, size 8
    0x48, 0x8b, 0x05, 0x00, 0x00, 0x00, 0x00, 0xc3,
};

static const unsigned char RODATA[] = {
    's', 'u', 'm', '=', '%', 'd', '\n', 0,
    0, 0, 0, 0, 0, 0, 0, 0,  // elf_msg_table: pointer, relocated below
};

static const unsigned char DATA[] = {
    0, 0, 0, 0, 0, 0, 0, 0,  // elf_msg_ptr: pointer, relocated below
    42, 0, 0, 0,             // elf_answer
    7, 0, 0, 0,              // elf_secret (local)
    0, 0, 0, 0,              // elf_abs32 (R_X86_64_32)
    0, 0, 0, 0,              // elf_abs32s (R_X86_64_32S)
};

static void add_sec(ElfObject *o, const char *name, uint32_t type, uint64_t flags,
                    uint64_t align, const void *bytes, size_t len, uint64_t nobits) {
    ElfSection s;
    memset(&s, 0, sizeof s);
    s.name = name;
    s.type = type;
    s.flags = flags;
    s.align = align;
    buf_init(&s.data);
    if (type == TELF_SHT_NOBITS) s.size = nobits;
    else if (bytes && len) buf_add(&s.data, bytes, len);
    vec_push(o->sections, s);
}

static void defsym(ElfObject *o, const char *name, int sec, uint64_t value, uint64_t size,
                   uint8_t type, uint8_t bind) {
    ElfSymbol y;
    memset(&y, 0, sizeof y);
    y.name = name;
    y.section = sec;
    y.value = value;
    y.size = size;
    y.type = type;
    y.bind = bind;
    vec_push(o->symbols, y);
}

static void reloc(ElfObject *o, int sec, uint64_t off, const char *sym, uint32_t type,
                  int64_t addend) {
    ElfReloc r;
    memset(&r, 0, sizeof r);
    r.section = sec;
    r.offset = off;
    r.symbol = sym;
    r.type = type;
    r.addend = addend;
    vec_push(o->relocs, r);
}

// Writes to /dev/null and expects a refusal whose sentence names the defect.
static int expect_refused(const char *what, const ElfObject *o, const char *needle) {
    char err[256] = "";
    if (elf_write("/dev/null", o, err, sizeof err)) {
        fprintf(stderr, "elf_writer_test: %s was accepted\n", what);
        return 1;
    }
    if (!strstr(err, needle)) {
        fprintf(stderr, "elf_writer_test: %s: error %s does not hold \"%s\"\n", what, err,
                needle);
        return 1;
    }
    return 0;
}

static int negative_checks(void) {
    // Duplicate symbol names.
    ElfObject o;
    memset(&o, 0, sizeof o);
    add_sec(&o, ".text", TELF_SHT_PROGBITS, TELF_SHF_ALLOC | TELF_SHF_EXECINSTR, 16, "x", 1, 0);
    defsym(&o, "same", 0, 0, 0, TELF_STT_FUNC, TELF_STB_GLOBAL);
    defsym(&o, "same", 0, 0, 0, TELF_STT_FUNC, TELF_STB_GLOBAL);
    if (expect_refused("duplicate symbol", &o, "duplicate symbol")) return 1;

    // A relocation naming a symbol the object does not define.
    memset(&o, 0, sizeof o);
    add_sec(&o, ".text", TELF_SHT_PROGBITS, TELF_SHF_ALLOC | TELF_SHF_EXECINSTR, 16,
            "\0\0\0\0", 4, 0);
    reloc(&o, 0, 0, "missing", TELF_R_X86_64_PLT32, -4);
    if (expect_refused("unknown relocation symbol", &o, "unknown symbol")) return 1;

    // A symbol pointing at a section that is not there.
    memset(&o, 0, sizeof o);
    add_sec(&o, ".text", TELF_SHT_PROGBITS, TELF_SHF_ALLOC | TELF_SHF_EXECINSTR, 16, "x", 1, 0);
    defsym(&o, "oob", 9, 0, 0, TELF_STT_FUNC, TELF_STB_GLOBAL);
    if (expect_refused("symbol section out of range", &o, "out of range")) return 1;

    // A section whose alignment is not a power of two.
    memset(&o, 0, sizeof o);
    add_sec(&o, ".text", TELF_SHT_PROGBITS, TELF_SHF_ALLOC | TELF_SHF_EXECINSTR, 3, "x", 1, 0);
    defsym(&o, "x", 0, 0, 1, TELF_STT_FUNC, TELF_STB_GLOBAL);
    if (expect_refused("misaligned section", &o, "not a power of two")) return 1;

    // A relocation whose operand runs past its section.
    memset(&o, 0, sizeof o);
    add_sec(&o, ".text", TELF_SHT_PROGBITS, TELF_SHF_ALLOC | TELF_SHF_EXECINSTR, 16,
            "\0\0\0\0", 4, 0);
    defsym(&o, "target", 0, 0, 1, TELF_STT_FUNC, TELF_STB_GLOBAL);
    reloc(&o, 0, 2, "target", TELF_R_X86_64_64, 0);
    if (expect_refused("relocation past the section", &o, "runs past")) return 1;

    // A symbol whose range runs past its section.
    memset(&o, 0, sizeof o);
    add_sec(&o, ".text", TELF_SHT_PROGBITS, TELF_SHF_ALLOC | TELF_SHF_EXECINSTR, 16,
            "\0\0\0\0", 4, 0);
    defsym(&o, "big", 0, 4, 1, TELF_STT_FUNC, TELF_STB_GLOBAL);
    if (expect_refused("symbol past the section", &o, "runs past")) return 1;

    // A relocation type this writer does not know.
    memset(&o, 0, sizeof o);
    add_sec(&o, ".text", TELF_SHT_PROGBITS, TELF_SHF_ALLOC | TELF_SHF_EXECINSTR, 16,
            "\0\0\0\0", 4, 0);
    defsym(&o, "t", 0, 0, 1, TELF_STT_FUNC, TELF_STB_GLOBAL);
    reloc(&o, 0, 0, "t", 999, 0);
    if (expect_refused("unknown relocation type", &o, "unsupported type")) return 1;
    return 0;
}

static const char *rname(uint32_t t) {
    switch (t) {
    case TELF_R_X86_64_64: return "R_X86_64_64";
    case TELF_R_X86_64_PC32: return "R_X86_64_PC32";
    case TELF_R_X86_64_PLT32: return "R_X86_64_PLT32";
    case TELF_R_X86_64_GOTPCREL: return "R_X86_64_GOTPCREL";
    case TELF_R_X86_64_32: return "R_X86_64_32";
    case TELF_R_X86_64_32S: return "R_X86_64_32S";
    case TELF_R_X86_64_GOTPCRELX: return "R_X86_64_GOTPCRELX";
    case TELF_R_X86_64_REX_GOTPCRELX: return "R_X86_64_REX_GOTPCRELX";
    }
    return "?";
}

static int write_fixture(const char *obj_path, const char *manifest_path) {
    ElfObject o;
    memset(&o, 0, sizeof o);
    add_sec(&o, ".text", TELF_SHT_PROGBITS, TELF_SHF_ALLOC | TELF_SHF_EXECINSTR, 16, TEXT,
            sizeof TEXT, 0);
    add_sec(&o, ".rodata", TELF_SHT_PROGBITS, TELF_SHF_ALLOC, 8, RODATA, sizeof RODATA, 0);
    add_sec(&o, ".data", TELF_SHT_PROGBITS, TELF_SHF_ALLOC | TELF_SHF_WRITE, 8, DATA,
            sizeof DATA, 0);
    add_sec(&o, ".bss", TELF_SHT_NOBITS, TELF_SHF_ALLOC | TELF_SHF_WRITE, 8, NULL, 0, 8);

    // Locals first, then globals/weaks in manifest order.
    defsym(&o, "elf_local_label", 0, 47, 0, TELF_STT_NOTYPE, TELF_STB_LOCAL);
    defsym(&o, "elf_secret", 2, 12, 4, TELF_STT_OBJECT, TELF_STB_LOCAL);
    defsym(&o, "add", 0, 0, 5, TELF_STT_FUNC, TELF_STB_GLOBAL);
    defsym(&o, "main", 0, 5, 42, TELF_STT_FUNC, TELF_STB_GLOBAL);
    defsym(&o, "elf_msg", 1, 0, 8, TELF_STT_OBJECT, TELF_STB_GLOBAL);
    defsym(&o, "elf_msg_table", 1, 8, 8, TELF_STT_OBJECT, TELF_STB_GLOBAL);
    defsym(&o, "elf_msg_ptr", 2, 0, 8, TELF_STT_OBJECT, TELF_STB_GLOBAL);
    defsym(&o, "elf_answer", 2, 8, 4, TELF_STT_OBJECT, TELF_STB_GLOBAL);
    defsym(&o, "elf_abs32", 2, 16, 4, TELF_STT_OBJECT, TELF_STB_GLOBAL);
    defsym(&o, "elf_abs32s", 2, 20, 4, TELF_STT_OBJECT, TELF_STB_GLOBAL);
    defsym(&o, "elf_counter", 3, 0, 8, TELF_STT_OBJECT, TELF_STB_GLOBAL);
    defsym(&o, "elf_weak_hook", 0, 47, 6, TELF_STT_FUNC, TELF_STB_WEAK);
    defsym(&o, "elf_answer_addr", 0, 53, 8, TELF_STT_FUNC, TELF_STB_GLOBAL);
    defsym(&o, "printf", TELF_SHN_UNDEF, 0, 0, TELF_STT_NOTYPE, TELF_STB_GLOBAL);
    defsym(&o, "elf_optional", TELF_SHN_UNDEF, 0, 0, TELF_STT_NOTYPE, TELF_STB_WEAK);

    reloc(&o, 0, 20, "add", TELF_R_X86_64_PLT32, -4);
    reloc(&o, 0, 27, "elf_msg_ptr", TELF_R_X86_64_PC32, -4);
    reloc(&o, 0, 36, "printf", TELF_R_X86_64_PLT32, -4);
    reloc(&o, 0, 56, "elf_answer", TELF_R_X86_64_REX_GOTPCRELX, -4);
    reloc(&o, 1, 8, "elf_msg", TELF_R_X86_64_64, 0);
    reloc(&o, 2, 0, "elf_msg", TELF_R_X86_64_64, 0);
    reloc(&o, 2, 16, "elf_answer", TELF_R_X86_64_32, 0);
    reloc(&o, 2, 20, "elf_answer", TELF_R_X86_64_32S, 0);

    char err[256] = "";
    if (!elf_write(obj_path, &o, err, sizeof err)) {
        fprintf(stderr, "elf_writer_test: write %s: %s\n", obj_path, err);
        return 1;
    }

    // Determinism: a second write of the same object is byte-identical.
    char *again = malloc(strlen(obj_path) + 3);
    if (!again) return 1;
    sprintf(again, "%s.2", obj_path);
    if (!elf_write(again, &o, err, sizeof err)) {
        fprintf(stderr, "elf_writer_test: write %s: %s\n", again, err);
        return 1;
    }
    FILE *a = fopen(obj_path, "rb");
    FILE *b = fopen(again, "rb");
    if (!a || !b) return 1;
    int ca, cb;
    long n = 0;
    do {
        ca = fgetc(a);
        cb = fgetc(b);
        if (ca != cb) {
            fprintf(stderr, "elf_writer_test: two writes of the same object differ at byte %ld\n",
                    n);
            return 1;
        }
        n++;
    } while (ca != EOF);
    fclose(a);
    fclose(b);
    unlink(again);
    free(again);

    FILE *m = fopen(manifest_path, "w");
    if (!m) return 1;
    fprintf(m, "S\t.text\tPROGBITS\tAX\t16\t%zu\n", sizeof TEXT);
    fprintf(m, "S\t.rodata\tPROGBITS\tA\t8\t%zu\n", sizeof RODATA);
    fprintf(m, "S\t.data\tPROGBITS\tWA\t8\t%zu\n", sizeof DATA);
    fprintf(m, "S\t.bss\tNOBITS\tWA\t8\t8\n");
    fprintf(m, "S\t.rela.text\tRELA\t\t8\t*\n");
    fprintf(m, "S\t.rela.rodata\tRELA\t\t8\t*\n");
    fprintf(m, "S\t.rela.data\tRELA\t\t8\t*\n");
    fprintf(m, "S\t.symtab\tSYMTAB\t\t8\t*\n");
    fprintf(m, "S\t.strtab\tSTRTAB\t\t1\t*\n");
    fprintf(m, "S\t.shstrtab\tSTRTAB\t\t1\t*\n");
    fprintf(m, "S\t.note.GNU-stack\tPROGBITS\t\t1\t0\n");

    fprintf(m, "Y\t.text\tSECTION\tLOCAL\t.text\t0\t0\n");
    fprintf(m, "Y\t.rodata\tSECTION\tLOCAL\t.rodata\t0\t0\n");
    fprintf(m, "Y\t.data\tSECTION\tLOCAL\t.data\t0\t0\n");
    fprintf(m, "Y\t.bss\tSECTION\tLOCAL\t.bss\t0\t0\n");
    fprintf(m, "Y\telf_local_label\tNOTYPE\tLOCAL\t.text\t47\t0\n");
    fprintf(m, "Y\telf_secret\tOBJECT\tLOCAL\t.data\t12\t4\n");
    fprintf(m, "Y\tadd\tFUNC\tGLOBAL\t.text\t0\t5\n");
    fprintf(m, "Y\tmain\tFUNC\tGLOBAL\t.text\t5\t42\n");
    fprintf(m, "Y\telf_msg\tOBJECT\tGLOBAL\t.rodata\t0\t8\n");
    fprintf(m, "Y\telf_msg_table\tOBJECT\tGLOBAL\t.rodata\t8\t8\n");
    fprintf(m, "Y\telf_msg_ptr\tOBJECT\tGLOBAL\t.data\t0\t8\n");
    fprintf(m, "Y\telf_answer\tOBJECT\tGLOBAL\t.data\t8\t4\n");
    fprintf(m, "Y\telf_abs32\tOBJECT\tGLOBAL\t.data\t16\t4\n");
    fprintf(m, "Y\telf_abs32s\tOBJECT\tGLOBAL\t.data\t20\t4\n");
    fprintf(m, "Y\telf_counter\tOBJECT\tGLOBAL\t.bss\t0\t8\n");
    fprintf(m, "Y\telf_weak_hook\tFUNC\tWEAK\t.text\t47\t6\n");
    fprintf(m, "Y\telf_answer_addr\tFUNC\tGLOBAL\t.text\t53\t8\n");
    fprintf(m, "Y\tprintf\tNOTYPE\tGLOBAL\tUND\t0\t0\n");
    fprintf(m, "Y\telf_optional\tNOTYPE\tWEAK\tUND\t0\t0\n");

    fprintf(m, "R\t.text\t20\t%s\tadd\t-4\n", rname(TELF_R_X86_64_PLT32));
    fprintf(m, "R\t.text\t27\t%s\telf_msg_ptr\t-4\n", rname(TELF_R_X86_64_PC32));
    fprintf(m, "R\t.text\t36\t%s\tprintf\t-4\n", rname(TELF_R_X86_64_PLT32));
    fprintf(m, "R\t.text\t56\t%s\telf_answer\t-4\n", rname(TELF_R_X86_64_REX_GOTPCRELX));
    fprintf(m, "R\t.rodata\t8\t%s\telf_msg\t0\n", rname(TELF_R_X86_64_64));
    fprintf(m, "R\t.data\t0\t%s\telf_msg\t0\n", rname(TELF_R_X86_64_64));
    fprintf(m, "R\t.data\t16\t%s\telf_answer\t0\n", rname(TELF_R_X86_64_32));
    fprintf(m, "R\t.data\t20\t%s\telf_answer\t0\n", rname(TELF_R_X86_64_32S));
    fclose(m);
    return 0;
}

int main(int argc, char **argv) {
    if (negative_checks() != 0) return 1;
    if (argc == 2 && strcmp(argv[1], "bad") == 0) return 0;
    if (argc != 4 || strcmp(argv[1], "write") != 0) {
        fprintf(stderr, "usage: %s bad | write <object.o> <manifest.txt>\n", argv[0]);
        return 2;
    }
    return write_fixture(argv[2], argv[3]);
}
