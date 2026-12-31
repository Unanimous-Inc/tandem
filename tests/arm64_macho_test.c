// End-to-end IR -> arm64 -> Mach-O object test for the hello fixture.

#include "../compiler/arm64_macho.h"
#include "../compiler/ir.h"

#include <stdio.h>
#include <string.h>

static int checks;
static int failures;

static void check(bool ok, const char *what, int line) {
    checks++;
    if (!ok) {
        failures++;
        fprintf(stderr, "arm64_macho_test: line %d: %s\n", line, what);
    }
}

#define CHECK(c) check((c), #c, __LINE__)

static const char HELLO_IR[] =
    "module {\n"
    "  internal const global @hello_msg align 1 size 6 data 104 101 108 108 111 10\n"
    "  internal const global @hello_descriptor align 8 size 8 ptr @hello_msg\n"
    "  declare @write(i32, ptr, i64) -> i64\n"
    "  declare @exit(i32) -> void\n"
    "  func @hello() -> i64 {\n"
    "  entry:\n"
    "    %0 = const i32 1\n"
    "    %1 = global @hello_msg\n"
    "    %2 = const i64 6\n"
    "    %3 = call @write(i32 %0, ptr %1, i64 %2) -> i64\n"
    "    %4 = const i32 0\n"
    "    call @exit(i32 %4) -> void\n"
    "    ret i64 %3\n"
    "  }\n"
    "}\n";

static const char FP_IR[] =
    "module {\n"
    "  func @dadd(f64, f64) -> f64 {\n"
    "  entry:\n"
    "    %2 = fadd f64 %0, %1\n"
    "    ret f64 %2\n"
    "  }\n"
    "}\n";

int main(int argc, char **argv) {
    IrParseError pe;
    IrModule *m = ir_parse_module(HELLO_IR, &pe);
    CHECK(m != NULL);
    if (!m) return 1;
    IrGlobal *desc = ir_module_find_global(m, "hello_descriptor");
    CHECK(desc != NULL && desc->ptr_init != NULL &&
          strcmp(desc->ptr_init, "hello_msg") == 0);

    Arm64Code code;
    arm64_code_init(&code);
    CHECK(arm64_emit_module(m, &code));
    CHECK(code.nfuncs == 1);
    if (code.nfuncs == 1) {
        CHECK(strcmp(code.funcs[0].name, "hello") == 0);
        CHECK(code.funcs[0].word == 0);
        CHECK(code.funcs[0].nwords > 0);
    }
    CHECK(code.nrelocs == 4);
    if (code.nrelocs == 4) {
        CHECK(code.relocs[0].kind == ARM64_RELOC_PAGE21);
        CHECK(strcmp(code.relocs[0].symbol, "hello_msg") == 0);
        CHECK(code.relocs[1].kind == ARM64_RELOC_PAGEOFF12);
        CHECK(strcmp(code.relocs[1].symbol, "hello_msg") == 0);
        CHECK(code.relocs[2].kind == ARM64_RELOC_BRANCH26);
        CHECK(strcmp(code.relocs[2].symbol, "write") == 0);
        CHECK(code.relocs[3].kind == ARM64_RELOC_BRANCH26);
        CHECK(strcmp(code.relocs[3].symbol, "exit") == 0);
    }

    MachObject obj;
    CHECK(arm64_macho_build(m, &code, &obj, NULL, 0) == true);
    CHECK(obj.sections.len == 2);
    if (obj.sections.len == 2) {
        MachSection *text = &obj.sections.data[0];
        MachSection *cst = &obj.sections.data[1];
        CHECK(strcmp(text->segname, "__TEXT") == 0);
        CHECK(strcmp(text->sectname, "__text") == 0);
        CHECK(text->data.len == code.nwords * 4);
        CHECK(text->relocs.len == 4);
        CHECK(strcmp(cst->segname, "__DATA") == 0);
        CHECK(strcmp(cst->sectname, "__const") == 0);
        CHECK(cst->data.len == 16);
        CHECK(memcmp(cst->data.data, "hello\n", 6) == 0);
        CHECK(cst->relocs.len == 1);
        if (cst->relocs.len == 1) {
            CHECK(cst->relocs.data[0].type == TMACH_RELOC_UNSIGNED);
            CHECK(cst->relocs.data[0].offset == 8);
            CHECK(cst->relocs.data[0].length == 3);
            CHECK(cst->relocs.data[0].pcrel == 0);
            CHECK(cst->relocs.data[0].symbol == 0);
        }
        if (text->relocs.len == 4) {
            CHECK(text->relocs.data[0].type == TMACH_RELOC_PAGE21);
            CHECK(text->relocs.data[0].pcrel == 1);
            CHECK(text->relocs.data[0].length == 2);
            CHECK(text->relocs.data[1].type == TMACH_RELOC_PAGEOFF12);
            CHECK(text->relocs.data[1].pcrel == 0);
            CHECK(text->relocs.data[2].type == TMACH_RELOC_BRANCH26);
            CHECK(text->relocs.data[2].pcrel == 1);
        }
    }
    CHECK(obj.symbols.len == 5);
    int imsg = -1, idesc = -1, ihello = -1, iwrite = -1, iexit = -1;
    for (int i = 0; i < obj.symbols.len; i++) {
        const char *n = obj.symbols.data[i].name;
        if (strcmp(n, "_hello_msg") == 0) imsg = i;
        else if (strcmp(n, "_hello_descriptor") == 0) idesc = i;
        else if (strcmp(n, "_hello") == 0) ihello = i;
        else if (strcmp(n, "_write") == 0) iwrite = i;
        else if (strcmp(n, "_exit") == 0) iexit = i;
    }
    CHECK(imsg >= 0 && idesc >= 0 && ihello >= 0 && iwrite >= 0 && iexit >= 0);
    if (imsg >= 0 && idesc >= 0 && ihello >= 0 && iwrite >= 0 && iexit >= 0) {
        CHECK(obj.symbols.data[imsg].bind == TMACH_BIND_LOCAL);
        CHECK(obj.symbols.data[idesc].value == 8);
        CHECK(obj.symbols.data[ihello].bind == TMACH_BIND_GLOBAL);
        CHECK(obj.symbols.data[ihello].section == 0);
        CHECK(obj.symbols.data[iwrite].section == -1);
        CHECK(obj.symbols.data[iexit].section == -1);
        CHECK(ihello < iwrite && iwrite < iexit);
    }

    if (argc > 1) {
        char err[256] = {0};
        CHECK(arm64_macho_write(m, argv[1], err, sizeof err));
        if (err[0]) fprintf(stderr, "arm64_macho_test: %s\n", err);
    }
    arm64_code_free(&code);
    ir_module_free(m);

    IrParseError fpe;
    IrModule *fpm = ir_parse_module(FP_IR, &fpe);
    CHECK(fpm != NULL);
    if (fpm) {
        MachObject fpobj;
        char fperr[256] = {0};
        CHECK(arm64_macho_emit(fpm, &fpobj, fperr, sizeof fperr));
        if (fperr[0]) fprintf(stderr, "arm64_macho_test: %s\n", fperr);
        CHECK(fpobj.sections.len == 1);
        CHECK(fpobj.symbols.len == 1);
        if (fpobj.sections.len == 1)
            CHECK(fpobj.sections.data[0].data.len > 0);
        ir_module_free(fpm);
    }

    if (failures) {
        fprintf(stderr, "arm64_macho_tests: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    printf("arm64_macho_tests: %d checks passed\n", checks);
    return 0;
}
