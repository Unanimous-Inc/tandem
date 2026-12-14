// Walks the host and method ids to prove that no two names share a value.
//
// The bug this exists to stop: a block of new functions added as an implicit
// run (`M_X = 921, M_Y, M_Z, ...`) walked nineteen entries into 930, which
// another family had already claimed. Both names compiled fine, the compiler
// and the runtime agreed on the wrong thing, and the first symptom was a
// Math function arriving at the filesystem dispatcher.
//
// Sentinels are the one allowed exception: M_FS_ASYNC_MIN and M_FS_ASYNC_MAX
// name the first and last id of their range, so they carry that id's value on
// purpose.
//
//   cc -std=c11 -I runtime tests/hostids.c -o hostids && ./hostids

#define TANDEM_HOST_IDS_NAMES
#include "hostmethods.h"

#include <stdio.h>
#include <string.h>

static int is_sentinel(const char *name) {
    static const char *const tails[] = {"_MIN", "_MAX", "_LAST"};
    size_t len = strlen(name);
    for (size_t i = 0; i < sizeof tails / sizeof tails[0]; i++) {
        size_t tail = strlen(tails[i]);
        if (len > tail && strcmp(name + len - tail, tails[i]) == 0) return 1;
    }
    return 0;
}

int main(void) {
    int problems = 0;
    for (int i = 0; i < TANDEM_HOST_IDS_COUNT; i++) {
        const TandemHostId *a = &TANDEM_HOST_IDS[i];
        if (a->id < 1) {
            fprintf(stderr, "hostids: %s has id %d, and 0 means no method\n",
                    a->name, a->id);
            problems++;
        }
        for (int j = i + 1; j < TANDEM_HOST_IDS_COUNT; j++) {
            const TandemHostId *b = &TANDEM_HOST_IDS[j];
            if (a->id != b->id) continue;
            if (is_sentinel(a->name) || is_sentinel(b->name)) continue;
            fprintf(stderr, "hostids: %s and %s share id %d\n",
                    a->name, b->name, a->id);
            problems++;
        }
    }
    if (problems) {
        fprintf(stderr, "hostids: %d problem%s\n", problems,
                problems == 1 ? "" : "s");
        return 1;
    }
    printf("hostids ok: %d ids, no value shared\n", TANDEM_HOST_IDS_COUNT);
    return 0;
}
