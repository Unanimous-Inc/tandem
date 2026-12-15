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

// The host tags are a second, older space with the same hazard: two objects on
// one number sends a call to the wrong dispatcher, and the language has no way
// to complain. `TANDEM_HOST_TAG_LIST` in runtime/tandem.h is the record; this
// walks it.
#define TANDEM_HOST_TAGS_NAMES
#include "tandem.h"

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

// How many rows TANDEM_HOST_TAG_LIST holds. Adding a host object bumps this
// number and its row in the same commit. Deleting a row and its macro together
// leaves every remaining check happy — there is no row left to assert against —
// so the count is the only thing that notices the list got shorter.
#define HOST_TAG_COUNT 26

// Tags are named HOST_*, and two of them sharing a number is the bug this
// whole file exists for. The list is small and ordered, so the O(n^2) walk the
// method ids use is fine here too.
static int check_host_tags(void) {
    int problems = 0;
    if (TANDEM_HOST_TAGS_COUNT != HOST_TAG_COUNT) {
        fprintf(stderr,
                "hostids: the host tag list holds %d rows and should hold %d: a "
                "row and its macro were removed together, or a new host was "
                "added without bumping HOST_TAG_COUNT\n",
                TANDEM_HOST_TAGS_COUNT, HOST_TAG_COUNT);
        problems++;
    }
    for (int i = 0; i < TANDEM_HOST_TAGS_COUNT; i++) {
        const TandemHostTag *a = &TANDEM_HOST_TAGS[i];
        uint64_t num = a->tag & 0x0000FFFFFFFFFFFFULL;
        if (num < 16) {
            fprintf(stderr, "hostids: %s has tag %llu, below the host range\n",
                    a->name, (unsigned long long)num);
            problems++;
        }
        for (int j = i + 1; j < TANDEM_HOST_TAGS_COUNT; j++) {
            const TandemHostTag *b = &TANDEM_HOST_TAGS[j];
            if ((a->tag & 0x0000FFFFFFFFFFFFULL) == (b->tag & 0x0000FFFFFFFFFFFFULL)) {
                fprintf(stderr, "hostids: %s and %s share host tag %llu\n", a->name,
                        b->name, (unsigned long long)num);
                problems++;
            }
        }
    }
    return problems;
}

int main(void) {
    int problems = check_host_tags();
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
    printf("hostids ok: %d ids and %d host tags, no value shared\n",
           TANDEM_HOST_IDS_COUNT, TANDEM_HOST_TAGS_COUNT);
    return 0;
}
