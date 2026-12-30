// Fixture for the Mach-O 64 writer (compiler/macho.c).
//
//   macho_writer_test bad
//   macho_writer_test write <object.o>
//   macho_writer_test scattered <object.o>
//
// Writes the built-in fixture and checks the bytes of the produced file
// against the Mach-O 64 header, load commands, section table, symbol table,
// string table and relocation entries; also checks determinism, the scattered
// relocation encoding, and that the writer refuses malformed objects.

#include "../compiler/macho.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint32_t rd32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const unsigned char *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

#define RINFO(sym, pcrel, len, ext, type) \
    ((uint32_t)(sym) | ((uint32_t)(pcrel) << 24) | ((uint32_t)(len) << 25) | \
     ((uint32_t)(ext) << 27) | ((uint32_t)(type) << 28))

static int failures = 0;
static void check(bool ok, const char *what) {
    if (!ok) {
        fprintf(stderr, "macho_writer_test: %s\n", what);
        failures++;
    }
}

static unsigned char *read_all(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) {
        fclose(f);
        return NULL;
    }
    unsigned char *buf = malloc((size_t)n ? (size_t)n : 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    if (got != (size_t)n) {
        free(buf);
        return NULL;
    }
    *out_len = (size_t)n;
    return buf;
}

static void add_sec(MachObject *o, const char *seg, const char *name, uint32_t flags,
                    uint64_t align, const void *bytes, size_t len) {
    MachSection s;
    memset(&s, 0, sizeof s);
    s.segname = seg;
    s.sectname = name;
    s.flags = flags;
    s.align = align;
    buf_init(&s.data);
    if (bytes && len) buf_add(&s.data, (const char *)bytes, len);
    vec_push(o->sections, s);
}

static void add_rel(MachObject *o, int sec, uint64_t offset, uint32_t type, int sym,
                    uint32_t target, uint64_t value, uint8_t pcrel, uint8_t length,
                    uint8_t scattered) {
    MachReloc r;
    memset(&r, 0, sizeof r);
    r.offset = offset;
    r.type = type;
    r.symbol = sym;
    r.target_section = target;
    r.value = value;
    r.pcrel = pcrel;
    r.length = length;
    r.scattered = scattered;
    vec_push(o->sections.data[sec].relocs, r);
}

static void defsym(MachObject *o, const char *name, int sec, uint64_t value, uint64_t size,
                   uint8_t bind) {
    MachSymbol y;
    memset(&y, 0, sizeof y);
    y.name = name;
    y.section = sec;
    y.value = value;
    y.size = size;
    y.bind = bind;
    vec_push(o->symbols, y);
}

static int expect_refused(const char *what, const MachObject *o, const char *needle) {
    char err[256] = "";
    if (macho_write("/dev/null", o, err, sizeof err)) {
        fprintf(stderr, "macho_writer_test: %s was accepted\n", what);
        return 1;
    }
    if (!strstr(err, needle)) {
        fprintf(stderr, "macho_writer_test: %s: error %s does not hold \"%s\"\n", what, err,
                needle);
        return 1;
    }
    return 0;
}

static int negative_checks(void) {
    MachObject o;
    memset(&o, 0, sizeof o);
    add_sec(&o, "__TEXT", "__text", 0, 16, "x", 1);
    defsym(&o, "same", 0, 0, 0, TMACH_BIND_GLOBAL);
    defsym(&o, "same", 0, 0, 0, TMACH_BIND_GLOBAL);
    if (expect_refused("duplicate symbol", &o, "duplicate symbol")) return 1;

    memset(&o, 0, sizeof o);
    add_sec(&o, "__TEXT", "__text", 0, 16, "x", 1);
    defsym(&o, "oob", 9, 0, 0, TMACH_BIND_GLOBAL);
    if (expect_refused("symbol section out of range", &o, "out of range")) return 1;

    memset(&o, 0, sizeof o);
    add_sec(&o, "__TEXT", "__text", 0, 3, "x", 1);
    defsym(&o, "x", 0, 0, 1, TMACH_BIND_GLOBAL);
    if (expect_refused("misaligned section", &o, "not a power of two")) return 1;

    memset(&o, 0, sizeof o);
    add_sec(&o, "__TEXT", "__text", 0, 16, "abcd", 4);
    defsym(&o, "big", 0, 4, 1, TMACH_BIND_GLOBAL);
    if (expect_refused("symbol past the section", &o, "runs past")) return 1;

    memset(&o, 0, sizeof o);
    add_sec(&o, "__TEXT", "a_section_name_longer_than_15", 0, 16, "x", 1);
    defsym(&o, "x", 0, 0, 1, TMACH_BIND_GLOBAL);
    if (expect_refused("overlong section name", &o, "longer than 15")) return 1;

    memset(&o, 0, sizeof o);
    add_sec(&o, "__TEXT", "__text", 0, 16, "x", 1);
    defsym(&o, "", 0, 0, 1, TMACH_BIND_GLOBAL);
    if (expect_refused("unnamed symbol", &o, "has no name")) return 1;

    memset(&o, 0, sizeof o);
    add_sec(&o, "__TEXT", "__text", 0, 16, "ab", 2);
    defsym(&o, "x", 0, 0, 1, TMACH_BIND_GLOBAL);
    add_rel(&o, 0, 0, TMACH_RELOC_BRANCH26, 0, 0, 0, 1, 2, 0);
    if (expect_refused("relocation outside its field", &o, "outside its")) return 1;

    memset(&o, 0, sizeof o);
    add_sec(&o, "__TEXT", "__text", 0, 16, "abcd", 4);
    defsym(&o, "x", 0, 0, 1, TMACH_BIND_GLOBAL);
    add_rel(&o, 0, 0, TMACH_RELOC_BRANCH26, 0, 0, 0, 0, 2, 0);
    if (expect_refused("branch26 without pcrel", &o, "PC-relative")) return 1;

    memset(&o, 0, sizeof o);
    add_sec(&o, "__TEXT", "__text", 0, 16, "abcd", 4);
    defsym(&o, "x", 0, 0, 1, TMACH_BIND_GLOBAL);
    add_rel(&o, 0, 0, 7, 0, 0, 0, 1, 2, 0);
    if (expect_refused("unknown relocation type", &o, "unknown type")) return 1;

    memset(&o, 0, sizeof o);
    add_sec(&o, "__TEXT", "__text", 0, 16, "abcd", 4);
    defsym(&o, "x", 0, 0, 1, TMACH_BIND_GLOBAL);
    add_rel(&o, 0, 0, TMACH_RELOC_BRANCH26, 9, 0, 0, 1, 2, 0);
    if (expect_refused("relocation symbol out of range", &o, "out of range")) return 1;

    memset(&o, 0, sizeof o);
    add_sec(&o, "__TEXT", "__text", 0, 16, "abcd", 4);
    defsym(&o, "x", 0, 0, 1, TMACH_BIND_GLOBAL);
    add_rel(&o, 0, 0, TMACH_RELOC_BRANCH26, -1, 3, 0, 1, 2, 0);
    if (expect_refused("relocation section out of range", &o, "out of range")) return 1;

    memset(&o, 0, sizeof o);
    add_sec(&o, "__TEXT", "__text", 0, 16, "abcdefgh", 8);
    defsym(&o, "x", 0, 0, 1, TMACH_BIND_GLOBAL);
    add_rel(&o, 0, 0, TMACH_RELOC_SUBTRACTOR, 0, 0, 0, 0, 3, 0);
    if (expect_refused("subtractor without unsigned", &o, "not followed")) return 1;

    memset(&o, 0, sizeof o);
    add_sec(&o, "__TEXT", "__text", 0, 16, "abcd", 4);
    defsym(&o, "x", 0, 0, 1, TMACH_BIND_GLOBAL);
    add_rel(&o, 0, 0, TMACH_RELOC_BRANCH26, 0, 0, 0x1000, 1, 2, 1);
    if (expect_refused("scattered relocation naming a symbol", &o, "names a symbol")) return 1;
    return 0;
}

static void check_fixture_bytes(const unsigned char *b, size_t len) {
    check(len > 32, "file holds a header");
    if (len < 32) return;
    check(rd32(b + 0) == TMACH_MAGIC_64, "magic is MH_MAGIC_64");
    check(rd32(b + 4) == TMACH_CPU_TYPE_ARM64, "cputype is arm64");
    check(rd32(b + 8) == TMACH_CPU_SUBTYPE_ARM64_ALL, "cpusubtype is arm64 all");
    check(rd32(b + 12) == TMACH_MH_OBJECT, "filetype is MH_OBJECT");
    check(rd32(b + 16) == 5, "five load commands");
    check(rd32(b + 20) == 512, "sizeofcmds is 512");

    // __TEXT segment with one section.
    check(rd32(b + 32) == TMACH_LC_SEGMENT_64, "first command is LC_SEGMENT_64");
    check(rd32(b + 36) == 152, "text segment cmdsize is 152");
    check(memcmp(b + 40, "__TEXT", 7) == 0, "first segment is __TEXT");
    check(rd64(b + 64) == 16, "__TEXT vmsize");
    check(rd32(b + 96) == 1, "__TEXT has one section");
    check(memcmp(b + 104, "__text", 7) == 0, "first section is __text");
    check(memcmp(b + 120, "__TEXT", 7) == 0, "first section names __TEXT");
    check(rd64(b + 136) == 0, "__text addr");
    check(rd64(b + 144) == 16, "__text size");
    uint32_t text_off = rd32(b + 152);
    check(rd32(b + 156) == 4, "__text align exponent is 4");
    check(rd32(b + 160) == 600, "__text reloff");
    check(rd32(b + 164) == 4, "__text nreloc");
    check(rd32(b + 168) == 0x80000400u, "__text flags");
    check(text_off == 544, "__text offset follows the 544-byte header and commands");
    check(memcmp(b + text_off,
                 "\x00\x00\x00\x94\x00\x00\x00\x90\x00\x00\x00\x91\x00\x00\x00\x94", 16) == 0,
          "__text bytes");

    // __DATA segment with __const and __data.
    uint64_t d = 32 + 152;
    check(rd32(b + d) == TMACH_LC_SEGMENT_64, "second command is LC_SEGMENT_64");
    check(rd32(b + d + 4) == 232, "data segment cmdsize is 232");
    check(memcmp(b + d + 8, "__DATA", 7) == 0, "second segment is __DATA");
    check(rd32(b + d + 64) == 2, "__DATA has two sections");
    check(memcmp(b + d + 72, "__const", 8) == 0, "first data section is __const");
    check(rd64(b + d + 72 + 40) == 13, "__const size");
    uint32_t const_off = rd32(b + d + 72 + 48);
    check(rd32(b + d + 72 + 60) == 0, "__const has no relocations");
    check(memcmp(b + const_off, "mach object\n", 12) == 0, "__const bytes");
    check(memcmp(b + d + 152, "__data", 7) == 0, "second data section is __data");
    check(rd64(b + d + 152 + 32) == 16, "__data addr follows aligned __const");
    check(rd64(b + d + 152 + 40) == 24, "__data size");
    uint32_t data_off = rd32(b + d + 152 + 48);
    check(data_off == 576, "__data offset");
    check(rd32(b + d + 152 + 56) == 632, "__data reloff");
    check(rd32(b + d + 152 + 60) == 4, "__data nreloc");

    // LC_SYMTAB, LC_BUILD_VERSION and LC_DYSYMTAB.
    uint64_t c = d + 232;
    check(rd32(b + c) == TMACH_LC_SYMTAB, "third command is LC_SYMTAB");
    check(rd32(b + c + 4) == 24, "LC_SYMTAB cmdsize");
    uint32_t symoff = rd32(b + c + 8);
    uint32_t nsyms = rd32(b + c + 12);
    uint32_t stroff = rd32(b + c + 16);
    uint32_t strsize = rd32(b + c + 20);
    check(nsyms == 6, "six symbols");
    check(symoff == 664, "symbol table follows the relocations");
    check(stroff == symoff + nsyms * 16, "string table follows the symbols");
    check(strsize == 92 && stroff + strsize == len, "string table size and end of file");
    check(rd32(b + c + 24) == TMACH_LC_BUILD_VERSION, "fourth command is LC_BUILD_VERSION");
    check(rd32(b + c + 28) == 24, "LC_BUILD_VERSION cmdsize");
    check(rd32(b + c + 32) == TMACH_PLATFORM_MACOS, "build platform is macOS");
    check(rd32(b + c + 36) == (14u << 16), "minos is 14.0");
    check(rd32(b + c + 40) == (14u << 16), "sdk is 14.0");
    check(rd32(b + c + 44) == 0, "no build tools");
    check(rd32(b + c + 48) == TMACH_LC_DYSYMTAB, "fifth command is LC_DYSYMTAB");
    check(rd32(b + c + 52) == 80, "LC_DYSYMTAB cmdsize");
    check(rd32(b + c + 56) == 0 && rd32(b + c + 60) == 2, "local symbols are first");
    check(rd32(b + c + 64) == 2 && rd32(b + c + 68) == 3, "external defined symbols next");
    check(rd32(b + c + 72) == 5 && rd32(b + c + 76) == 1, "undefined symbols last");

    // Locals first, then globals and weaks.
    static const char *const names[] = {"_fixture_helper", "_fixture_msg", "_fixture_entry",
                                        "_fixture_table",  "_fixture_weak", "_fixture_external"};
    static const uint8_t types[] = {0x0e, 0x0e, 0x0f, 0x0f, 0x0f, 0x01};
    static const uint8_t sects[] = {1, 2, 1, 3, 1, 0};
    static const uint16_t descs[] = {0, 0, 0, 0, TMACH_N_WEAK_DEF, 0};
    static const uint64_t values[] = {12, 0, 0, 0, 12, 0};
    for (uint32_t i = 0; i < 6; i++) {
        const unsigned char *e = b + symoff + i * 16;
        uint32_t strx = rd32(e);
        const char *name = (char *)(b + stroff + strx);
        check(strcmp(name, names[i]) == 0, "symbol name");
        check(e[4] == types[i], "symbol n_type");
        check(e[5] == sects[i], "symbol n_sect");
        check((uint16_t)(e[6] | (e[7] << 8)) == descs[i], "symbol n_desc");
        check(rd64(e + 8) == values[i], "symbol n_value");
    }

    // Relocation entries: 4 in __text, 4 in __data, sorted by address.
    static const uint32_t trel_addr[] = {0, 4, 8, 12};
    static const uint32_t trel_info[] = {
        RINFO(5, 1, 2, 1, TMACH_RELOC_BRANCH26), RINFO(1, 1, 2, 1, TMACH_RELOC_PAGE21),
        RINFO(1, 0, 2, 1, TMACH_RELOC_PAGEOFF12), RINFO(1, 1, 2, 0, TMACH_RELOC_BRANCH26)};
    for (int i = 0; i < 4; i++) {
        check(rd32(b + 600 + i * 8) == trel_addr[i], "text relocation address");
        check(rd32(b + 600 + i * 8 + 4) == trel_info[i], "text relocation info");
    }
    static const uint32_t drel_addr[] = {0, 8, 8, 16};
    static const uint32_t drel_info[] = {
        RINFO(1, 0, 3, 1, TMACH_RELOC_UNSIGNED), RINFO(1, 0, 3, 1, TMACH_RELOC_SUBTRACTOR),
        RINFO(3, 0, 3, 1, TMACH_RELOC_UNSIGNED), RINFO(2, 0, 3, 0, TMACH_RELOC_UNSIGNED)};
    for (int i = 0; i < 4; i++) {
        check(rd32(b + 632 + i * 8) == drel_addr[i], "data relocation address");
        check(rd32(b + 632 + i * 8 + 4) == drel_info[i], "data relocation info");
    }
}

static int write_fixture(const char *obj_path) {
    MachObject o;
    macho_fixture(&o);
    char err[256] = "";
    if (!macho_write(obj_path, &o, err, sizeof err)) {
        fprintf(stderr, "macho_writer_test: write %s: %s\n", obj_path, err);
        return 1;
    }
    char *again = malloc(strlen(obj_path) + 3);
    if (!again) return 1;
    sprintf(again, "%s.2", obj_path);
    if (!macho_write(again, &o, err, sizeof err)) {
        fprintf(stderr, "macho_writer_test: write %s: %s\n", again, err);
        free(again);
        return 1;
    }
    size_t len = 0, len2 = 0;
    unsigned char *a = read_all(obj_path, &len);
    unsigned char *b = read_all(again, &len2);
    unlink(again);
    free(again);
    if (!a || !b) {
        fprintf(stderr, "macho_writer_test: cannot read back the object\n");
        free(a);
        free(b);
        return 1;
    }
    if (len != len2 || memcmp(a, b, len) != 0) {
        fprintf(stderr, "macho_writer_test: two writes of the same object differ\n");
        free(a);
        free(b);
        return 1;
    }
    check_fixture_bytes(a, len);
    free(a);
    free(b);
    return failures != 0;
}

static int write_scattered(const char *obj_path) {
    MachObject o;
    memset(&o, 0, sizeof o);
    static const unsigned char CODE[4] = {0x00, 0x00, 0x00, 0x94};
    add_sec(&o, "__TEXT", "__text", 0, 16, CODE, sizeof CODE);
    add_rel(&o, 0, 0, TMACH_RELOC_BRANCH26, -1, 0, 0x1000, 1, 2, 1);
    char err[256] = "";
    if (!macho_write(obj_path, &o, err, sizeof err)) {
        fprintf(stderr, "macho_writer_test: write %s: %s\n", obj_path, err);
        return 1;
    }
    size_t len = 0;
    unsigned char *b = read_all(obj_path, &len);
    if (!b || len < 337) {
        fprintf(stderr, "macho_writer_test: scattered object is truncated\n");
        free(b);
        return 1;
    }
    check(rd32(b + 16) == 4, "scattered object has four commands");
    check(rd32(b + 20) == 280, "scattered object sizeofcmds");
    check(rd32(b + 164) == 1, "scattered object text nreloc");
    check(rd32(b + 160) == 328, "scattered object text reloff");
    uint32_t w0 = rd32(b + 328), w1 = rd32(b + 332);
    check(w0 == ((2u << 24) | (2u << 28) | (1u << 30) | (1u << 31)), "scattered word 0");
    check(w1 == 0x1000, "scattered r_value");
    free(b);
    return failures != 0;
}

int main(int argc, char **argv) {
    if (negative_checks() != 0) return 1;
    if (argc == 2 && strcmp(argv[1], "bad") == 0) return 0;
    if (argc == 3 && strcmp(argv[1], "write") == 0) return write_fixture(argv[2]);
    if (argc == 3 && strcmp(argv[1], "scattered") == 0) return write_scattered(argv[2]);
    fprintf(stderr, "usage: %s bad | write <object.o> | scattered <object.o>\n", argv[0]);
    return 2;
}
