// Tandem compiler driver.
//
//   tandem run   <file.tdm>          compile and run
//   tandem build <file.tdm> -o out   compile to a native binary
//   tandem build --shared a.tdm -o libfoo.so
//                                    compile to a loadable library
//   tandem ir    <file.tdm>          print the LLVM IR
//   tandem asm   <file.tdm>          print the generated assembly
//   tandem asm   --assemble <file.s> encode x86-64 assembly and print the listing
//   tandem asm   --disassemble <file.bin>
//                                    print AT&T assembly for a raw byte file
//   tandem fmt   <file-or-dir>...    rewrite sources into the canonical layout
//   tandem check <file.tdm>          typecheck only; writes nothing
//   tandem lint  <file-or-dir>...    warn about suspicious code
//   tandem repl                      a line-at-a-time session
//   tandem pkg   <dir>...            resolve a local package and its order
//   tandem update                    install a release over this install
//
// `run`, `build` and `check` also accept a package directory, and use the
// entry module of the package.tdm in it.

#include "ast.h"
#include "version.h"
#include "ir_verify.h"

void compile_to_ir(const char *path, Buf *out);
int compile_ir_command(const char *path, const char *opt, Buf *out);
int build(const char *path, const char *out_path, const char *opt, bool keep, bool debug);
int build_cached(const char *path, const char *out_path, const char *opt, bool keep, bool debug);
int build_macho_exec(const char *path, const char *out_path);
void build_add_lib(const char *item);
void build_add_lib_dir(const char *dir);
void build_set_tier(int tier);
void build_set_backend(int backend);
void build_set_tiny(bool tiny);
int build_backend(void);
int build_library(const char *path, const char *out_path, const char *opt, bool keep);
int build_c_library(const char *path, const char *out_path, const char *opt, bool keep,
                    const char *header_path);
int build_wasm(const char *path, const char *out_path, const char *opt, bool keep);
int emit_assembly(const char *path, const char *opt, Buf *out);
int x64_cli_assemble(const char *path, const char *out_path);
int x64_cli_disassemble(const char *path);
int run_source(const char *path, const char *opt, bool keep, bool debug, int prog_argc,
               char **prog_argv);
int fmt_command(int argc, char **argv);
int check_source(const char *path);
int lint_command(int argc, char **argv);
int repl_command(void);
int pkg_command(int argc, char **argv);
int update_command(int argc, char **argv);
int test_command(int argc, char **argv);
int web_command(int argc, char **argv);
int new_command(int argc, char **argv);
int objdump_command(int argc, char **argv);
int runtime_prebuilt_command(int argc, char **argv);
char *pkg_driver(const char *dir);

static const char *USAGE =
    "Usage: tandem <command> [options] <file.tdm>\n"
    "\n"
    "Commands\n"
    "  run      compile to a native binary and run it, passing any arguments\n"
    "           after the file to the program (`tandem run app.tdm -- a b`)\n"
    "  build    compile to a native binary\n"
    "           --shared writes a loadable library instead: its exports, a\n"
    "           manifest, and the runtime left to the host that loads it\n"
    "           --c-shared writes a self-contained C ABI module: its exports\n"
    "           as plain C functions, a TDMCAB1 manifest, and a runtime\n"
    "  exports  print the surface a compiled library offers (`tandem exports\n"
    "           libfoo.so`), read from the file without loading it; `--json`\n"
    "           prints it as one JSON object for tooling\n"
    "  ir       print the own IR for a core-tier program (LLVM IR otherwise)\n"
    "  wasm     compile to a wasm32-wasip1 module (see playground/)\n"
    "  asm      print the assembly clang would produce, or --assemble a\n"
    "           file.s into a listing (with -o for the raw bytes) or\n"
    "           --disassemble a raw byte file back to AT&T assembly\n"
    "  fmt      rewrite sources into the canonical layout (see `tandem fmt -h`)\n"
    "  check    typecheck only: report diagnostics, write nothing, link nothing\n"
    "  lint     warnings for unused or unreachable code (see `tandem lint -h`)\n"
    "  repl     read a line, compile it with the session, print the value\n"
    "  pkg      resolve a local package directory (see `tandem pkg -h`)\n"
    "  test     run the case files (see `tandem test --watch`)\n"
    "  web dev  build and live-reload a web app on 127.0.0.1\n"
    "  web build  emit a deployable out dir with fingerprinted assets\n"
    "  new      create a project from a template: tandem new webapp <dir>\n"
    "  objdump  print an object file's header, sections, symbols and relocations\n"
    "  runtime-prebuilt <dir>  write the runtime's prebuilt objects under <dir> (--no-tdm skips the Tandem modules)\n"
    "  update   install a release over this install (see `tandem update -h`)\n"
    "  version  print the version a release is tagged with\n"
    "\n"
    "Options\n"
    "  -o <path>     output path for build (default: the input name without .tdm)\n"
    "  -O0 .. -O3    optimisation level (default: -O3)\n"
    "  -g            include debug info for the runtime in the binary\n"
    "  --shared      (build) write a shared object instead of an executable\n"
    "  --c-shared    (build) write a C ABI module: exports callable from C and\n"
    "                from an `extern module` declaration\n"
    "  --c-header <p> (build) with --c-shared, write the C header for the module\n"
    "  --keep        keep the generated .ll next to the binary\n"
    "  --verify      (ir) verify canonical IR text instead of compiling\n"
    "  --lib <x>     link a library: a bare name is -l<name>, a path is the file\n"
    "  --lib-path <d> add a library search directory, recorded in the rpath\n"
    "  --no-std      build without the standard library (the core tier)\n"
    "  --tiny        (v5.1, build) freestanding single-segment ELF; now the\n"
    "                default for core-tier programs on the own backend (kept for\n"
    "                compatibility; richer tiers fall back to the full binary)\n"
    "  --tier <t>    runtime tier: core, alloc or std (default: std)\n"
    "  --backend <b> code generator: llvm (default) or own (x86-64 frame slots)\n"
    "                (TANDEM_BACKEND sets the same switch)\n"
    "  --target arm64-darwin  (build) emit an arm64 Mach-O executable from\n"
    "                canonical IR input instead of building source\n"
    "  -h, --help    show this message\n";

static char *strip_extension(const char *file) {
    const char *base = strrchr(file, '/');
    base = base ? base + 1 : file;
    const char *dot = strrchr(base, '.');
    size_t len = dot && dot != base ? (size_t)(dot - file) : strlen(file);
    return arena_strndup(file, len);
}

// Kept at file scope: the error handler unwinds with longjmp, which may
// clobber automatic variables.
static struct {
    bool asm_assemble;
    bool asm_disassemble;
    bool shared;
    bool c_shared;
    const char *c_header;
    const char *command;
    const char *file;
    const char *out;
    const char *opt;
    const char *target;
    bool keep;
    bool debug;
    bool verify;
    bool tiny;
    int tier; // -1: not given on the command line
    int backend; // -1 not given, 0 llvm, 1 own
    // The program's own arguments, after the file (or after `--`), for `run`.
    char **prog_argv;
    int prog_argc;
} opts = {false, false, false, false, NULL, NULL, NULL, NULL, "-O3", NULL,
          false, false, false, false, -1, -1, NULL, 0};

// Returns an exit status, or -1 to continue.
static int parse_args(int argc, char **argv) {
    opts.command = argc > 1 ? argv[1] : NULL;
    bool forwards = opts.command && strcmp(opts.command, "run") == 0;
    bool end_of_options = false;
    for (int i = 2; i < argc; i++) {
        const char *arg = argv[i];
        if (!end_of_options && strcmp(arg, "--") == 0) {
            if (!forwards) {
                fprintf(stderr, "tandem: -- is only meaningful for `run`\n\n%s", USAGE);
                return 2;
            }
            end_of_options = true;
            continue;
        }
        // Once the file is known, `run` forwards the rest untouched: a program's
        // own `-g` or `--keep` is the program's, not the driver's.
        if (opts.file && forwards) {
            opts.prog_argv[opts.prog_argc++] = argv[i];
            continue;
        }
        if (end_of_options) {
            opts.file = arg;
            continue;
        }
        if (strcmp(arg, "-o") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "tandem: -o needs a path\n\n%s", USAGE);
                return 2;
            }
            opts.out = argv[++i];
        } else if (strlen(arg) == 3 && arg[0] == '-' && arg[1] == 'O' &&
                   (arg[2] == '0' || arg[2] == '1' || arg[2] == '2' || arg[2] == '3' ||
                    arg[2] == 's')) {
            opts.opt = arg;
        } else if (strcmp(arg, "-g") == 0) {
            opts.debug = true;
        } else if (strcmp(arg, "--assemble") == 0) {
            opts.asm_assemble = true;
        } else if (strcmp(arg, "--disassemble") == 0) {
            opts.asm_disassemble = true;
        } else if (strcmp(arg, "--shared") == 0) {
            opts.shared = true;
        } else if (strcmp(arg, "--c-shared") == 0) {
            opts.c_shared = true;
        } else if (strcmp(arg, "--c-header") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "tandem: --c-header needs a path\n\n%s", USAGE);
                return 2;
            }
            opts.c_header = argv[++i];
        } else if (strcmp(arg, "--keep") == 0) {
            opts.keep = true;
        } else if (strcmp(arg, "--verify") == 0) {
            opts.verify = true;
        } else if (strcmp(arg, "--no-std") == 0) {
            opts.tier = TIER_CORE;
        } else if (strcmp(arg, "--tiny") == 0) {
            opts.tiny = true;
        } else if (strcmp(arg, "--target") == 0 || strncmp(arg, "--target=", 9) == 0) {
            const char *t;
            if (strcmp(arg, "--target") == 0) {
                if (i + 1 >= argc) {
                    fprintf(stderr, "tandem: --target needs a target name\n\n%s", USAGE);
                    return 2;
                }
                t = argv[++i];
            } else {
                t = arg + 9;
            }
            if (strcmp(t, "arm64-darwin") != 0 && strcmp(t, "arm64-apple-macos") != 0) {
                fprintf(stderr, "tandem: unknown target '%s': use arm64-darwin\n", t);
                return 2;
            }
            opts.target = "arm64-darwin";
        } else if (strcmp(arg, "--backend") == 0 || strncmp(arg, "--backend=", 10) == 0) {
            const char *b;
            if (strcmp(arg, "--backend") == 0) {
                if (i + 1 >= argc) {
                    fprintf(stderr, "tandem: --backend needs llvm or own\n\n%s", USAGE);
                    return 2;
                }
                b = argv[++i];
            } else {
                b = arg + 10;
            }
            if (strcmp(b, "own") == 0) opts.backend = 1;
            else if (strcmp(b, "llvm") == 0) opts.backend = 0;
            else {
                fprintf(stderr, "tandem: unknown backend '%s': use llvm or own\n", b);
                return 2;
            }
        } else if (strcmp(arg, "--tier") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "tandem: --tier needs core, alloc or std\n\n%s", USAGE);
                return 2;
            }
            const char *t = argv[++i];
            if (strcmp(t, "core") == 0) opts.tier = TIER_CORE;
            else if (strcmp(t, "alloc") == 0) opts.tier = TIER_ALLOC;
            else if (strcmp(t, "std") == 0) opts.tier = TIER_STD;
            else {
                fprintf(stderr, "tandem: unknown tier '%s': use core, alloc or std\n", t);
                return 2;
            }
        } else if (strcmp(arg, "--lib") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "tandem: --lib needs a library name or path\n\n%s",
                        USAGE);
                return 2;
            }
            build_add_lib(argv[++i]);
        } else if (strcmp(arg, "--lib-path") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "tandem: --lib-path needs a directory\n\n%s", USAGE);
                return 2;
            }
            build_add_lib_dir(argv[++i]);
        } else if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            fputs(USAGE, stdout);
            return 0;
        } else if (arg[0] == '-') {
            fprintf(stderr, "Unknown option %s\n\n%s", arg, USAGE);
            return 2;
        } else {
            opts.file = arg;
        }
    }
    if (!opts.command || !opts.file) {
        fputs(USAGE, stdout);
        return opts.command ? 2 : 0;
    }
    return -1;
}

// Prints the error an ERR_TRY region unwound with.
static void report_error(void) {
    if (g_err_line > 0)
        fprintf(stderr, "%s:%d:%d: %s\n", g_err_file ? g_err_file : "tandem",
                g_err_line, g_err_col, g_err_msg);
    else
        fprintf(stderr, "%s: %s\n", g_err_file ? g_err_file : "tandem", g_err_msg);
}

int main(int argc, char **argv) {
    // The version a release is tagged with, from `VERSION` through the header
    // the Makefile generates. It is answered before anything else so it needs
    // neither a runtime nor a file.
    if (argc == 2 && (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "version") == 0)) {
        printf("tandem %s\n", TANDEM_VERSION);
        return 0;
    }
    // `update` replaces this binary, so it takes no file and runs before the
    // single-file parser below.
    if (argc > 1 && strcmp(argv[1], "update") == 0) return update_command(argc - 2, argv + 2);
    // `fmt` and `lint` take a list of paths rather than one file, so they
    // dispatch before the single-file option parser below.
    if (argc > 1 && strcmp(argv[1], "repl") == 0) {
        if (argc > 2 && (strcmp(argv[2], "-h") == 0 || strcmp(argv[2], "--help") == 0)) {
            fputs(USAGE, stdout);
            return 0;
        }
        ErrFrame top;
        if (ERR_TRY(top)) {
            ERR_END(top);
            report_error();
            return 1;
        }
        int status = repl_command();
        ERR_END(top);
        return status;
    }
    if (argc > 1 && strcmp(argv[1], "pkg") == 0) return pkg_command(argc - 2, argv + 2);
    // `exports` reads one file and runs nothing, so it needs no error frame.
    if (argc > 1 && strcmp(argv[1], "exports") == 0) {
        bool json = false;
        const char *lib = NULL;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--json") == 0 && !json) json = true;
            else if (!lib) lib = argv[i];
            else lib = NULL;
        }
        if (!lib) {
            fprintf(stderr, "usage: tandem exports [--json] <library>\n");
            return 2;
        }
        return exports_command(lib, json);
    }
    if (argc > 1 && strcmp(argv[1], "lint") == 0) {
        ErrFrame top;
        if (ERR_TRY(top)) {
            ERR_END(top);
            report_error();
            return 2;
        }
        int status = lint_command(argc - 2, argv + 2);
        ERR_END(top);
        return status;
    }
    if (argc > 1 && strcmp(argv[1], "fmt") == 0) {
        ErrFrame top;
        if (ERR_TRY(top)) {
            ERR_END(top);
            report_error();
            return 2;
        }
        int status = fmt_command(argc - 2, argv + 2);
        ERR_END(top);
        return status;
    }
    // `test` takes paths and a flag, not a single file, so it runs before the
    // ordinary argument parse.
    if (argc >= 2 && strcmp(argv[1], "test") == 0) {
        return test_command(argc - 2, argv + 2);
    }
    if (argc >= 2 && strcmp(argv[1], "web") == 0) {
        return web_command(argc - 1, argv + 1);
    }
    if (argc >= 2 && strcmp(argv[1], "new") == 0) {
        return new_command(argc - 1, argv + 1);
    }
    if (argc >= 2 && strcmp(argv[1], "objdump") == 0) {
        return objdump_command(argc - 2, argv + 2);
    }
    if (argc >= 2 && strcmp(argv[1], "runtime-prebuilt") == 0) {
        return runtime_prebuilt_command(argc - 2, argv + 2);
    }

    // At most argc - 2 arguments can belong to the program, and one slot past
    // the last keeps argv NULL-terminated for execvp.
    opts.prog_argv = calloc((size_t)argc + 1, sizeof(char *));
    if (!opts.prog_argv) fatal_error("out of memory");
    int early = parse_args(argc, argv);
    if (early >= 0) return early;
    // A package directory stands for its entry module. Resolved before the
    // error frame below, so `file` is written once.
    struct stat st;
    if (opts.file && stat(opts.file, &st) == 0 && S_ISDIR(st.st_mode))
        opts.file = pkg_driver(opts.file);

    if (opts.tier >= 0) build_set_tier(opts.tier);
    if (opts.tiny) build_set_tiny(true);
    if (opts.backend >= 0) build_set_backend(opts.backend);
    const char *command = opts.command;
    const char *file = opts.file;
    const char *out = opts.out;
    const char *opt = opts.opt;
    const char *target = opts.target;
    bool keep = opts.keep;
    bool debug = opts.debug;
    bool keep_shared = opts.shared;
    if (keep_shared && strcmp(command, "run") == 0) {
        fprintf(stderr, "tandem: --shared is a build option; `run` compiles an executable\n");
        return 2;
    }
    bool c_shared = opts.c_shared;
    const char *c_header = opts.c_header;
    if (c_shared && strcmp(command, "run") == 0) {
        fprintf(stderr,
                "tandem: --c-shared is a build option; `run` compiles an executable\n");
        return 2;
    }
    if (c_shared && keep_shared) {
        fprintf(stderr, "tandem: --shared and --c-shared are two different ABIs; pick one\n");
        return 2;
    }

    ErrFrame top;
    if (ERR_TRY(top)) {
        ERR_END(top);
        report_error();
        return 1;
    }

    int status = 0;
    if (strcmp(command, "check") == 0) {
        status = check_source(file);
    } else if (strcmp(command, "ir") == 0) {
        if (opts.verify) {
            status = ir_verify_command(file);
        } else {
            Buf ir;
            buf_init(&ir);
            status = compile_ir_command(file, opt, &ir);
            if (status == 0) fwrite(ir.data ? ir.data : "", 1, ir.len, stdout);
        }
    } else if (strcmp(command, "asm") == 0) {
        if (opts.asm_assemble) {
            status = x64_cli_assemble(file, out);
        } else if (opts.asm_disassemble) {
            status = x64_cli_disassemble(file);
        } else {
            Buf asm_text;
            buf_init(&asm_text);
            status = emit_assembly(file, opt, &asm_text);
            fwrite(asm_text.data ? asm_text.data : "", 1, asm_text.len, stdout);
            if (status != 0 && build_backend() != 1) fprintf(stderr, "tandem: llc failed\n");
        }
    } else if (strcmp(command, "wasm") == 0) {
        char *target = out ? arena_strdup(out) : str_fmt("%s.wasm", strip_extension(file));
        status = build_wasm(file, target, opt, keep);
        if (status != 0) fprintf(stderr, "tandem: wasm build failed\n");
    } else if (strcmp(command, "build") == 0) {
        char *out_name = out ? arena_strdup(out) : strip_extension(file);
        if (keep_shared && !out) out_name = str_fmt("%s.so", out_name);
        if (c_shared && !out) out_name = str_fmt("%s.so", out_name);
        status = target ? build_macho_exec(file, out_name)
                 : c_shared ? build_c_library(file, out_name, opt, keep, c_header)
                 : keep_shared ? build_library(file, out_name, opt, keep)
                               : build_cached(file, out_name, opt, keep, debug);
        if (status != 0 && !target)
            fprintf(stderr, build_backend() == 1 ? "tandem: own backend failed\n"
                                                 : "tandem: clang failed\n");
    } else if (strcmp(command, "run") == 0) {
        status = run_source(file, opt, keep, debug, opts.prog_argc, opts.prog_argv);
    } else {
        ERR_END(top);
        fprintf(stderr, "Unknown command '%s'\n\n%s", command, USAGE);
        return 2;
    }
    ERR_END(top);
    return status;
}
