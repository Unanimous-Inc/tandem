// Direct linking without a C driver: the linker's argv is built here, not by
// clang. GNU ld is the default tool; `TANDEM_LLD` names ld.lld instead.

#include "link.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <glob.h>

#ifndef __APPLE__

// Where glibc distributions keep crt1.o, crti.o and crtn.o. The first
// directory that holds all three wins.
static const char *const crt_dirs[] = {
    "/usr/lib/x86_64-linux-gnu",
    "/usr/lib64",
    "/usr/lib",
    "/lib/x86_64-linux-gnu",
    "/lib64",
    NULL,
};

// The program interpreter the kernel runs for a dynamically linked PIE.
static const char *const interp_paths[] = {
    "/lib64/ld-linux-x86-64.so.2",
    "/lib/x86_64-linux-gnu/ld-linux-x86-64.so.2",
    NULL,
};

static bool is_file(const char *path) { return access(path, R_OK) == 0; }

#endif

// GNU ld from binutils is the default because a build without clang must not
// start an LLVM linker either: `ld` is not an LLVM tool. `TANDEM_LLD` names
// ld.lld, the bundled linker the release still ships until the own linker (S7).
const char *lld_link_tool(void) {
    const char *env = getenv("TANDEM_LLD");
    if (env && *env) return env;
    return "ld";
}

int lld_link(const LldLink *spec, char *err, size_t errcap) {
#ifdef __APPLE__
    (void)spec;
    if (err && errcap) snprintf(err, errcap, "the own link is an x86-64 ELF link; Mach-O lands with S6");
    return -1;
#else
#define FAIL(...)                                                             \
    do {                                                                      \
        if (err && errcap) snprintf(err, errcap, __VA_ARGS__);                \
        return -1;                                                            \
    } while (0)
    if (!spec || !spec->out_path || spec->nobjects <= 0)
        FAIL("nothing to link");

    if (spec->shared) {
        char crti[512] = "", crtn[512] = "", crtbegin[512] = "", crtend[512] = "";
        char gccdir[512] = "";
        for (int i = 0; crt_dirs[i]; i++) {
            snprintf(crti, sizeof(crti), "%s/crti.o", crt_dirs[i]);
            snprintf(crtn, sizeof(crtn), "%s/crtn.o", crt_dirs[i]);
            if (is_file(crti) && is_file(crtn)) break;
            crti[0] = 0;
        }
        glob_t sg;
        if (glob("/usr/lib/gcc/x86_64-*/*/crtbeginS.o", 0, NULL, &sg) == 0 &&
            sg.gl_pathc > 0) {
            const char *path = sg.gl_pathv[sg.gl_pathc - 1];
            snprintf(crtbegin, sizeof(crtbegin), "%s", path);
            const char *slash = strrchr(path, '/');
            if (slash) {
                size_t dl = (size_t)(slash - path);
                if (dl >= sizeof(crtend)) dl = sizeof(crtend) - 1;
                memcpy(crtend, path, dl);
                crtend[dl] = 0;
                if (dl < sizeof(gccdir)) {
                    memcpy(gccdir, path, dl);
                    gccdir[dl] = 0;
                }
                snprintf(crtend + dl, sizeof(crtend) - dl, "/crtendS.o");
                if (!is_file(crtend)) crtbegin[0] = 0;
            }
        }
        globfree(&sg);
        size_t cap = (size_t)spec->nobjects + (size_t)spec->nlibs +
                     (size_t)spec->nlib_dirs * 2 + (size_t)spec->nflags + 24;
        char **argv = calloc(cap, sizeof(char *));
        if (!argv) FAIL("out of memory");
        int n = 0;
        const char *tool = lld_link_tool();
        argv[n++] = (char *)tool;
        argv[n++] = (char *)"-shared";
        argv[n++] = (char *)"-o";
        argv[n++] = (char *)spec->out_path;
        if (spec->version_script) {
            char *vs = malloc(strlen(spec->version_script) + 18);
            if (!vs) { free(argv); FAIL("out of memory"); }
            sprintf(vs, "--version-script=%s", spec->version_script);
            argv[n++] = vs;
        }
        if (crti[0]) argv[n++] = crti;
        if (crtbegin[0]) argv[n++] = crtbegin;
        for (int i = 0; i < spec->nflags && (size_t)n + 1 < cap; i++)
            argv[n++] = (char *)spec->flags[i];
        for (int i = 0; i < spec->nobjects && (size_t)n + 1 < cap; i++)
            argv[n++] = (char *)spec->objects[i];
        for (int i = 0; i < spec->nlib_dirs && (size_t)n + 3 < cap; i++) {
            char *dash_L = malloc(strlen(spec->lib_dirs[i]) + 3);
            if (!dash_L) FAIL("out of memory");
            sprintf(dash_L, "-L%s", spec->lib_dirs[i]);
            argv[n++] = dash_L;
        }
        if (gccdir[0]) {
            char *dash_L = malloc(strlen(gccdir) + 3);
            if (!dash_L) FAIL("out of memory");
            sprintf(dash_L, "-L%s", gccdir);
            argv[n++] = dash_L;
        }
        for (int i = 0; i < spec->nlibs && (size_t)n + 1 < cap; i++)
            argv[n++] = (char *)spec->libs[i];
        if (crtend[0]) argv[n++] = crtend;
        if (crtn[0]) argv[n++] = crtn;
        argv[n] = NULL;
        if ((size_t)n + 1 > cap) FAIL("link argument list overflowed");

        pid_t pid = fork();
        if (pid < 0) {
            int e = errno;
            free(argv);
            FAIL("cannot start %s: %s", tool, strerror(e));
        }
        if (pid == 0) {
            execvp(tool, argv);
            _exit(127);
        }
        int status = 0;
        while (waitpid(pid, &status, 0) < 0) {
            if (errno != EINTR) {
                int e = errno;
                free(argv);
                FAIL("waiting for %s failed: %s", tool, strerror(e));
            }
        }
        free(argv);
        if (WIFEXITED(status)) {
            int code = WEXITSTATUS(status);
            if (code == 127) FAIL("%s did not start (not on PATH)", tool);
            return code;
        }
        return -1;
    }

    // The startup objects come from one directory so their layout agrees. A
    // PIE executable starts through Scrt1.o; the non-PIE crt1.o is the fallback.
    char crt1[512], crti[512], crtn[512], crtdir[512] = "";
    bool have_crt = false;
    for (int i = 0; crt_dirs[i]; i++) {
        snprintf(crt1, sizeof(crt1), "%s/Scrt1.o", crt_dirs[i]);
        if (!is_file(crt1)) snprintf(crt1, sizeof(crt1), "%s/crt1.o", crt_dirs[i]);
        snprintf(crti, sizeof(crti), "%s/crti.o", crt_dirs[i]);
        snprintf(crtn, sizeof(crtn), "%s/crtn.o", crt_dirs[i]);
        if (is_file(crt1) && is_file(crti) && is_file(crtn)) {
            have_crt = true;
            snprintf(crtdir, sizeof(crtdir), "%s", crt_dirs[i]);
            break;
        }
    }
    if (!have_crt)
        FAIL("cannot find crt1.o/Scrt1.o, crti.o and crtn.o for the own link (looked in "
             "/usr/lib and /lib)");

    // crtbeginS.o/crtendS.o from GCC's driver directory carry the frame and
    // constructor tables; include them when the machine has them.
    char crtbegin[512] = "", crtend[512] = "", gccdir[512] = "";
    glob_t g;
    if (glob("/usr/lib/gcc/x86_64-*/*/crtbeginS.o", 0, NULL, &g) == 0 && g.gl_pathc > 0) {
        const char *path = g.gl_pathv[g.gl_pathc - 1];
        snprintf(crtbegin, sizeof(crtbegin), "%s", path);
        const char *slash = strrchr(path, '/');
        if (slash) {
            size_t dl = (size_t)(slash - path);
            if (dl >= sizeof(gccdir)) dl = sizeof(gccdir) - 1;
            memcpy(gccdir, path, dl);
            gccdir[dl] = 0;
            snprintf(crtend, sizeof(crtend), "%s/crtendS.o", gccdir);
            if (!is_file(crtend)) crtbegin[0] = 0;
        }
    }
    globfree(&g);

    const char *interp = NULL;
    for (int i = 0; interp_paths[i]; i++)
        if (is_file(interp_paths[i])) {
            interp = interp_paths[i];
            break;
        }
    if (!interp) FAIL("cannot find the x86-64 program interpreter (ld-linux-x86-64.so.2)");

    // lld, -pie, --dynamic-linker <p>, -o <out>, crt1, crti, flags, objects,
    // libraries (two argv per search directory), crtn, NULL.
    size_t cap = (size_t)spec->nobjects + (size_t)spec->nlibs + (size_t)spec->nlib_dirs * 3 +
                 (size_t)spec->nflags + 32;
    char **argv = calloc(cap, sizeof(char *));
    if (!argv) FAIL("out of memory");
    int n = 0;
    const char *tool = lld_link_tool();
    argv[n++] = (char *)tool;
    argv[n++] = (char *)"-pie";
    argv[n++] = (char *)"--dynamic-linker";
    argv[n++] = (char *)interp;
    argv[n++] = (char *)"-o";
    argv[n++] = (char *)spec->out_path;
    argv[n++] = crt1;
    argv[n++] = crti;
    if (crtbegin[0]) argv[n++] = crtbegin;
    // The startup objects' directory and GCC's library directory, so -lc,
    // -lm and -lgcc resolve exactly as clang's driver would find them.
    char *dash_L_crt = malloc(strlen(crtdir) + 3);
    if (!dash_L_crt) FAIL("out of memory");
    sprintf(dash_L_crt, "-L%s", crtdir);
    argv[n++] = dash_L_crt;
    if (gccdir[0]) {
        char *dash_L_gcc = malloc(strlen(gccdir) + 3);
        if (!dash_L_gcc) FAIL("out of memory");
        sprintf(dash_L_gcc, "-L%s", gccdir);
        argv[n++] = dash_L_gcc;
    }
    for (int i = 0; i < spec->nflags && (size_t)n + 1 < cap; i++) argv[n++] = (char *)spec->flags[i];
    for (int i = 0; i < spec->nobjects && (size_t)n + 1 < cap; i++)
        argv[n++] = (char *)spec->objects[i];
    for (int i = 0; i < spec->nlib_dirs && (size_t)n + 4 < cap; i++) {
        char *dash_L = malloc(strlen(spec->lib_dirs[i]) + 3);
        char *rpath = malloc(strlen(spec->lib_dirs[i]) + 14);
        if (!dash_L || !rpath) FAIL("out of memory");
        sprintf(dash_L, "-L%s", spec->lib_dirs[i]);
        sprintf(rpath, "-rpath=%s", spec->lib_dirs[i]);
        argv[n++] = dash_L;
        argv[n++] = rpath;
    }
    for (int i = 0; i < spec->nlibs && (size_t)n + 1 < cap; i++) argv[n++] = (char *)spec->libs[i];
    if (crtend[0]) argv[n++] = crtend;
    argv[n++] = crtn;
    argv[n] = NULL;
    if ((size_t)n + 1 > cap) FAIL("link argument list overflowed");

    pid_t pid = fork();
    if (pid < 0) {
        int e = errno;
        free(argv);
        FAIL("cannot start %s: %s", tool, strerror(e));
    }
    if (pid == 0) {
        execvp(tool, argv);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            int e = errno;
            free(argv);
            FAIL("waiting for %s failed: %s", tool, strerror(e));
        }
    }
    free(argv);
    if (WIFEXITED(status)) {
        int code = WEXITSTATUS(status);
        if (code == 127) FAIL("%s did not start (not on PATH)", tool);
        return code;
    }
    return -1;
#undef FAIL
#endif
}
