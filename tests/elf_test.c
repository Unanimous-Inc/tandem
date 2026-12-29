// Fixture for the ELF64 writer (compiler/elf.c).
//
//   elf_test write <object.o> <manifest.txt>
//
// Builds one relocatable object holding two text functions, a string, a
// pointer table, data, bss, a weak symbol and relocations of every kind the
// backend emits. The manifest names exactly what was intended; the driver
// (tests/elf-tests.sh) links the object with ld.lld and runs it, and
// tests/elf-crosscheck.py compares the manifest against readelf.

#include "../compiler/elf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static const char *rname(uint32_t t) {
    switch (t) {
        case ELF_R_X86_64_64: return "R_X86_64_64";
        case ELF_R_X86_64_PC32: return "R_X86_64_PC32";
        case ELF_R_X86_64_PLT32: return "R_X86_64_PLT32";
        case ELF_R_X86_64_GOTPCREL: return "R_X86_64_GOTPCREL";
        case ELF_R_X86_64_32: return "R_X86_64_32";
        case ELF_R_X86_64_32S: return "R_X86_64_32S";
        case ELF_R_X86_64_GOTPCRELX: return "R_X86_64_GOTPCRELX";
        case ELF_R_X86_64_REX_GOTPCRELX: return "R_X86_64_REX_GOTPCRELX";
    }
    return "?";
}

static int build_bad_checks(void) {
    ElfObj *o = elf_new();
    if (!o) return 1;
    int s = elf_add_text(o, ".text", "\0\0\0\0", 4);
    if (s < 0) return 1;
    if (elf_append(o, 99, "x", 1) != UINT64_MAX) return 1;
    if (elf_reloc(o, s, 0, 1, 999, 0) != -1) return 1;
    if (elf_reloc(o, s, 2, 1, ELF_R_X86_64_PLT32, 0) != -1) return 1;
    if (elf_define_sym(o, s, "too_big", 4, 1, ELF_GLOBAL, ELF_OBJECT) != -1) return 1;
    elf_free(o);
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 2 || strcmp(argv[1], "bad") != 0) {
        if (argc != 4 || strcmp(argv[1], "write") != 0) {
            fprintf(stderr, "usage: %s write <object.o> <manifest.txt>\n", argv[0]);
            return 2;
        }
    }
    if (build_bad_checks() != 0) {
        fprintf(stderr, "elf_test: negative checks failed\n");
        return 1;
    }
    if (argc == 2) return 0;

    ElfObj *o = elf_new();
    if (!o) return 1;

    int text = elf_add_text(o, ".text", TEXT, sizeof TEXT);
    int rodata = elf_add_rodata(o, ".rodata", RODATA, sizeof RODATA);
    int data = elf_add_data(o, ".data", DATA, sizeof DATA);
    int bss = elf_add_bss(o, ".bss", 8, 8);
    int note = elf_gnu_stack(o);
    if (text < 0 || rodata < 0 || data < 0 || bss < 0 || note < 0) {
        fprintf(stderr, "elf_test: section: %s\n", elf_error(o));
        return 1;
    }

    int local_label = elf_define_sym(o, text, "elf_local_label", 47, 0,
                                     ELF_LOCAL, ELF_NOTYPE);
    int secret = elf_define_sym(o, data, "elf_secret", 12, 4, ELF_LOCAL,
                                ELF_OBJECT);
    int add = elf_define_sym(o, text, "add", 0, 5, ELF_GLOBAL, ELF_FUNC);
    int main_sym = elf_define_sym(o, text, "main", 5, 42, ELF_GLOBAL, ELF_FUNC);
    int msg = elf_define_sym(o, rodata, "elf_msg", 0, 8, ELF_GLOBAL, ELF_OBJECT);
    int msg_table = elf_define_sym(o, rodata, "elf_msg_table", 8, 8,
                                   ELF_GLOBAL, ELF_OBJECT);
    int msg_ptr = elf_define_sym(o, data, "elf_msg_ptr", 0, 8, ELF_GLOBAL,
                                 ELF_OBJECT);
    int answer = elf_define_sym(o, data, "elf_answer", 8, 4, ELF_GLOBAL,
                                ELF_OBJECT);
    int abs32 = elf_define_sym(o, data, "elf_abs32", 16, 4, ELF_GLOBAL,
                               ELF_OBJECT);
    int abs32s = elf_define_sym(o, data, "elf_abs32s", 20, 4, ELF_GLOBAL,
                                ELF_OBJECT);
    int counter = elf_define_sym(o, bss, "elf_counter", 0, 8, ELF_GLOBAL,
                                 ELF_OBJECT);
    int weak = elf_define_sym(o, text, "elf_weak_hook", 47, 6, ELF_WEAK,
                              ELF_FUNC);
    int answer_addr = elf_define_sym(o, text, "elf_answer_addr", 53, 8,
                                     ELF_GLOBAL, ELF_FUNC);
    int printf_sym = elf_undef_sym(o, "printf", ELF_GLOBAL, ELF_NOTYPE);
    int optional = elf_undef_sym(o, "elf_optional", ELF_WEAK, ELF_NOTYPE);
    if (local_label < 0 || secret < 0 || add < 0 || main_sym < 0 || msg < 0 ||
        msg_table < 0 || msg_ptr < 0 || answer < 0 || abs32 < 0 || abs32s < 0 ||
        counter < 0 || weak < 0 || answer_addr < 0 || printf_sym < 0 ||
        optional < 0) {
        fprintf(stderr, "elf_test: symbol: %s\n", elf_error(o));
        return 1;
    }

    if (elf_reloc(o, text, 20, add, ELF_R_X86_64_PLT32, -4) != 0 ||
        elf_reloc(o, text, 27, msg_ptr, ELF_R_X86_64_PC32, -4) != 0 ||
        elf_reloc(o, text, 36, printf_sym, ELF_R_X86_64_PLT32, -4) != 0 ||
        elf_reloc(o, rodata, 8, msg, ELF_R_X86_64_64, 0) != 0 ||
        elf_reloc(o, data, 0, msg, ELF_R_X86_64_64, 0) != 0 ||
        elf_reloc(o, text, 56, answer, ELF_R_X86_64_REX_GOTPCRELX, -4) != 0 ||
        elf_reloc(o, data, 16, answer, ELF_R_X86_64_32, 0) != 0 ||
        elf_reloc(o, data, 20, answer, ELF_R_X86_64_32S, 0) != 0) {
        fprintf(stderr, "elf_test: reloc: %s\n", elf_error(o));
        return 1;
    }

    // Determinism: two builds are byte-identical.
    size_t len1 = 0, len2 = 0;
    uint8_t *b1 = elf_build(o, &len1);
    uint8_t *b2 = elf_build(o, &len2);
    if (!b1 || !b2 || len1 != len2 || memcmp(b1, b2, len1) != 0) {
        fprintf(stderr, "elf_test: build not deterministic\n");
        return 1;
    }
    free(b1);
    free(b2);

    if (elf_write(o, argv[2]) != 0) {
        fprintf(stderr, "elf_test: write %s: %s\n", argv[2], elf_error(o));
        return 1;
    }

    FILE *m = fopen(argv[3], "w");
    if (!m) return 1;
    fprintf(m, "S\t.text\tPROGBITS\tAX\t16\t%zu\n", sizeof TEXT);
    fprintf(m, "S\t.rodata\tPROGBITS\tA\t8\t%zu\n", sizeof RODATA);
    fprintf(m, "S\t.data\tPROGBITS\tWA\t8\t%zu\n", sizeof DATA);
    fprintf(m, "S\t.bss\tNOBITS\tWA\t8\t8\n");
    fprintf(m, "S\t.note.GNU-stack\tPROGBITS\t\t1\t0\n");
    fprintf(m, "S\t.rela.text\tRELA\tI\t8\t*\n");
    fprintf(m, "S\t.rela.rodata\tRELA\tI\t8\t*\n");
    fprintf(m, "S\t.rela.data\tRELA\tI\t8\t*\n");
    fprintf(m, "S\t.symtab\tSYMTAB\t\t8\t*\n");
    fprintf(m, "S\t.strtab\tSTRTAB\t\t1\t*\n");
    fprintf(m, "S\t.shstrtab\tSTRTAB\t\t1\t*\n");

    fprintf(m, "Y\t.text\tSECTION\tLOCAL\t.text\t0\t0\n");
    fprintf(m, "Y\t.rodata\tSECTION\tLOCAL\t.rodata\t0\t0\n");
    fprintf(m, "Y\t.data\tSECTION\tLOCAL\t.data\t0\t0\n");
    fprintf(m, "Y\t.bss\tSECTION\tLOCAL\t.bss\t0\t0\n");
    fprintf(m, "Y\t.note.GNU-stack\tSECTION\tLOCAL\t.note.GNU-stack\t0\t0\n");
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

    fprintf(m, "R\t.text\t20\t%s\tadd\t-4\n", rname(ELF_R_X86_64_PLT32));
    fprintf(m, "R\t.text\t27\t%s\telf_msg_ptr\t-4\n", rname(ELF_R_X86_64_PC32));
    fprintf(m, "R\t.text\t36\t%s\tprintf\t-4\n", rname(ELF_R_X86_64_PLT32));
    fprintf(m, "R\t.text\t56\t%s\telf_answer\t-4\n",
            rname(ELF_R_X86_64_REX_GOTPCRELX));
    fprintf(m, "R\t.rodata\t8\t%s\telf_msg\t0\n", rname(ELF_R_X86_64_64));
    fprintf(m, "R\t.data\t0\t%s\telf_msg\t0\n", rname(ELF_R_X86_64_64));
    fprintf(m, "R\t.data\t16\t%s\telf_answer\t0\n", rname(ELF_R_X86_64_32));
    fprintf(m, "R\t.data\t20\t%s\telf_answer\t0\n", rname(ELF_R_X86_64_32S));
    fclose(m);

    elf_free(o);
    return 0;
}
