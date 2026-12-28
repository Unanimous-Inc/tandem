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
#include <stdlib.h>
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

// The floor: the host tag list may not get shorter than this. A floor rather
// than an exact count, because an exact count has to be bumped by every PR that
// adds a host, and that is a line two concurrent namespaces both edit.
//
// What the floor does and does not catch: while the list holds exactly this
// many rows, it catches a row and its macro removed together, since nothing
// else would notice. Once the list has grown past it, it no longer does — so
// the guarantee moved to `tests/hostids.txt`, the checked-in manifest of every
// name and value that this file's `--print` mode produces and the `ids` tooling
// check compares. A pair that disappears or changes fails there, and that is
// the check which actually holds "no id moves".
#define HOST_TAG_MIN 28

// Tags are named HOST_*, and two of them sharing a number is the bug this
// whole file exists for. The list is small and ordered, so the O(n^2) walk the
// method ids use is fine here too.
static int check_host_tags(void) {
    int problems = 0;
    if (TANDEM_HOST_TAGS_COUNT < HOST_TAG_MIN) {
        fprintf(stderr,
                "hostids: the host tag list holds %d rows and must hold at least "
                "%d: a row and its macro were removed together\n",
                TANDEM_HOST_TAGS_COUNT, HOST_TAG_MIN);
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

// --print writes the manifest the `ids` tooling check compares against: every
// name with its value, in list order, sections marked with a leading `#`. It is
// generated here rather than written by hand, so the manifest cannot describe a
// tree that never existed, and it is checked in rather than computed from the
// tree, so that a moved id fails instead of moving with the code.
static void print_manifest(void) {
    printf("# host method ids\n");
    for (int i = 0; i < TANDEM_HOST_IDS_COUNT; i++)
        printf("%s %d\n", TANDEM_HOST_IDS[i].name, TANDEM_HOST_IDS[i].id);
    printf("# host tags\n");
    for (int i = 0; i < TANDEM_HOST_TAGS_COUNT; i++)
        printf("%s %llu\n", TANDEM_HOST_TAGS[i].name,
               (unsigned long long)(TANDEM_HOST_TAGS[i].tag & 0x0000FFFFFFFFFFFFULL));
}

// ---- routing -------------------------------------------------------------
//
// An id needs more than a name and a number to be callable. `method_is_host`
// in tandem.h decides whether a run-time-typed call is a host method at all,
// and the host switch in builtins.c decides which family serves it. Both are
// hand-written lists, and a new id that nobody adds to them compiles, passes
// uniqueness, and fails as "unknown method" or "unknown host method" the first
// time a program calls it — three runs of that in one afternoon is what this
// mode is for.
//
//   hostids --check <root>
//
// Reads <root>/runtime/builtins.c: an id inside a family range is routed by
// that range test, and an id outside every range has to be named in the switch
// by hand. Either way it has to answer true from method_is_host.
static int in_family_range(int id) {
    return (id >= M_NET_MIN && id <= M_NET_MAX) ||
           (id >= M_NET2_MIN && id <= M_NET2_MAX) ||
           (id >= M_HTTP_MIN && id <= M_HTTP_MAX) ||
           (id >= M_HTTP2_MIN && id <= M_HTTP2_MAX) ||
           (id >= M_HTTP3_MIN && id <= M_HTTP3_MAX) ||
           (id >= M_WS_MIN && id <= M_WS_MAX) ||
           (id >= M_WS2_MIN && id <= M_WS2_MAX) ||
           (id >= M_H2_MIN && id <= M_H2_MAX) ||
           (id >= M_FS_MIN && id <= M_FS_MAX) ||
           (id >= M_FS2_MIN && id <= M_FS2_MAX) ||
           (id >= M_FS_JOB_MIN && id <= M_FS_JOB_MAX) ||
           (id >= M_FS_TEMP_MIN && id <= M_FS_TEMP_MAX) ||
           (id >= M_OS_MIN && id <= M_OS_MAX) ||
           (id >= M_STREAM_MIN && id <= M_STREAM_MAX) ||
           (id >= M_IMAGE_MIN && id <= M_IMAGE_MAX) ||
           (id >= M_CANVAS_MIN && id <= M_CANVAS_MAX) ||
           (id >= M_PROCESS_MIN && id <= M_PROCESS_MAX) ||
           (id >= M_DNS_MIN && id <= M_DNS_MAX) ||
           (id >= M_TAR_MIN && id <= M_TAR_MAX) ||
           (id >= M_ZIP_MIN && id <= M_ZIP_MAX) ||
           (id >= M_LZ4_MIN && id <= M_LZ4_MAX) ||
           (id >= M_SNAPPY_MIN && id <= M_SNAPPY_MAX) ||
           (id >= M_ZSTD_MIN && id <= M_ZSTD_MAX) ||
           (id >= M_XZ_MIN && id <= M_XZ_MAX) ||
           (id >= M_CSV_MIN && id <= M_CSV_MAX) ||
           (id >= M_TOML_MIN && id <= M_TOML_MAX) ||
           (id >= M_CBOR_MIN && id <= M_CBOR_MAX) ||
           (id >= M_MSGPACK_MIN && id <= M_MSGPACK_MAX) ||
           (id >= M_YAML_MIN && id <= M_YAML_MAX) ||
           (id >= M_PROTO_MIN && id <= M_PROTO_MAX) ||
           (id >= M_MD_MIN && id <= M_MD_MAX) ||
           (id >= M_TOON_MIN && id <= M_TOON_MAX) ||
           (id >= M_CRUSH_MIN && id <= M_CRUSH_MAX) ||
           (id >= M_JSTREAM_MIN && id <= M_JSTREAM_MAX);
}

static char *slurp(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long len = ftell(f);
    if (len < 0) { fclose(f); return NULL; }
    rewind(f);
    char *buf = (char *)malloc((size_t)len + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)len, f);
    fclose(f);
    buf[got] = '\0';
    return buf;
}

// Every runtime source is read once: a static function answers through the file
// that owns it, and only an id that nothing names and nothing routes is a bug.
static const char *const RUNTIME_SOURCES[] = {
    "builtins.c", "fs.c", "os.c", "net.c", "dns.c", "http.c", "ws.c", "h2.c",
    "stream.c", "process.c", "sqlite.c", "unicode.c", "zlib.c", "tar.c", "zip.c", "lz4.c", "snappy.c", "zstd.c", "xz.c", "crush.c", "csv.c", "toml.c", "cbor.c", "msgpack.c", "yaml.c", "proto.c", "md.c", "toon.c", "jsonstream.c", "core.c",
    "objects.c", "regex.c", "coro.c", "log.c", NULL,
};

// Ids that are declared and reserved but wire nothing yet. The check fails on a
// dead id by design, so an entry here is a debt with an owner: delete it when
// the door is wired, and the check starts guarding that id from then on.
static const char *const KNOWN_UNWIRED[] = {
    // Date's statics answer as class methods with their own ids, so these four
    // host ids are reserved duplicates that nothing calls. They cannot be
    // removed without renumbering, which the manifest forbids.
    "M_DATE_NOW", "M_DATE_PARSE", "M_DATE_TO_ISO", "M_DATE_UTC", NULL};

static int is_known_unwired(const char *name) {
    for (int i = 0; KNOWN_UNWIRED[i]; i++)
        if (strcmp(KNOWN_UNWIRED[i], name) == 0) return 1;
    return 0;
}

static int check_routing(const char *root) {
    char path[4096];
    char *sources[sizeof RUNTIME_SOURCES / sizeof RUNTIME_SOURCES[0]];
    int nsrc = 0;
    for (int i = 0; RUNTIME_SOURCES[i]; i++) {
        snprintf(path, sizeof path, "%s/runtime/%s", root, RUNTIME_SOURCES[i]);
        sources[nsrc++] = slurp(path);
    }
    if (!sources[0]) {
        fprintf(stderr, "hostids: cannot read %s/runtime/builtins.c\n", root);
        return 1;
    }
    int problems = 0;
    for (int i = 0; i < TANDEM_HOST_IDS_COUNT; i++) {
        const TandemHostId *a = &TANDEM_HOST_IDS[i];
        if (is_sentinel(a->name) || is_known_unwired(a->name)) continue;

        int named_somewhere = 0;
        for (int k = 0; k < nsrc; k++)
            if (sources[k] && strstr(sources[k], a->name)) { named_somewhere = 1; break; }

        // An id whose value sits in no family range and which is not named in
        // the host switch is the shape that cost three runs: the switch routes
        // by range, so an id outside every range has to be spelled out there by
        // hand, and nothing else says so.
        if (method_is_host(a->id) && !in_family_range(a->id) &&
            !strstr(sources[0], a->name)) {
            fprintf(stderr,
                    "hostids: %s has id %d, is a host method outside every family "
                    "range, and runtime/builtins.c never names it: the host switch "
                    "answers \"unknown host method\"\n",
                    a->name, a->id);
            problems++;
            continue;
        }
        if (named_somewhere) continue;
        if (method_is_host(a->id) || method_is_str(a->id) || method_is_arr(a->id) ||
            method_is_regex(a->id) || method_is_coro(a->id) ||
            method_is_num(a->id) || method_is_bool(a->id) ||
            method_is_promise(a->id))
            continue;
        fprintf(stderr,
                "hostids: %s has id %d and nothing in the runtime routes or names "
                "it: a run-time-typed call answers \"unknown method\"\n",
                a->name, a->id);
        problems++;
    }
    for (int k = 0; k < nsrc; k++) free(sources[k]);
    return problems;
}

int main(int argc, char **argv) {
    if (argc > 1 && strcmp(argv[1], "--print") == 0) {
        print_manifest();
        return 0;
    }
    if (argc > 2 && strcmp(argv[1], "--check") == 0) {
        int problems = check_routing(argv[2]);
        if (problems) {
            fprintf(stderr, "hostids: %d routing problem%s\n", problems,
                    problems == 1 ? "" : "s");
            return 1;
        }
        return 0;
    }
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
