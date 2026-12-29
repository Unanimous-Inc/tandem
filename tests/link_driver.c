// Calls compiler/link.c on the command line: link_driver <out> <object>...
#include "link.h"

#include <stdio.h>

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: link_driver <out> <object>...\n");
        return 2;
    }
    const char *libs[] = {"-lc", "-lm"};
    const char *flags[] = {"--export-dynamic"};
    LldLink spec = {0};
    spec.out_path = argv[1];
    spec.objects = (const char *const *)(argv + 2);
    spec.nobjects = argc - 2;
    spec.libs = libs;
    spec.nlibs = 2;
    spec.flags = flags;
    spec.nflags = 1;
    char err[512] = {0};
    int rc = lld_link(&spec, err, sizeof(err));
    if (rc != 0)
        fprintf(stderr, "link_driver: %s (rc=%d)\n",
                err[0] ? err : "ld.lld failed", rc);
    return rc == 0 ? 0 : 1;
}
