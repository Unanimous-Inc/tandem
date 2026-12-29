// A plain PIE program for tests/link.sh: the object runs when lld_link has
// put the C startup files, the dynamic linker path and libc in place.
#include <stdio.h>

int main(void) {
    puts("own link");
    return 0;
}
