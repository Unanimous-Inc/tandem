// Tandem: one crash, as the bytes Sentry is given.
//
// The event is built from a closed set of fields -- the signal and its name,
// the install id when there is one, the Tandem version and the reporter's own
// name -- so there is no place for a source path, a message, a program's
// output, a host name, a user name, an address, an environment variable, an
// argument list or a duration to travel. That is a property of this file
// rather than a promise: no field here is filled from anything the program
// printed or from the machine it ran on. Sentry's protocol requires an event
// id, and it is generated per event and stored nowhere, so two events cannot
// be joined by it; the install id is the one thing that deliberately can join
// them, and it is random, rotatable and derived from nothing.

#include "report.h"
#include "version.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void event_id(char out[33]) {
    unsigned char b[16];
    bool ok = false;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        ok = read(fd, b, sizeof b) == (ssize_t)sizeof b;
        close(fd);
    }
    if (!ok) {
        // No entropy source. An event id still has to be unique per event, and
        // it is not an id of anything: a clock and a counter are enough.
        static unsigned counter;
        struct timespec now;
        clock_gettime(CLOCK_REALTIME, &now);
        unsigned long mix = (unsigned long)now.tv_nsec * 2654435761u +
                            (unsigned long)now.tv_sec + ++counter;
        for (size_t i = 0; i < sizeof b; i++) {
            mix = mix * 6364136223846793005ul + 1442695040888963407ul;
            b[i] = (unsigned char)(mix >> 33);
        }
    }
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof b; i++) {
        out[i * 2] = hex[b[i] >> 4];
        out[i * 2 + 1] = hex[b[i] & 15];
    }
    out[32] = 0;
}

static void stamp(char out[32]) {
    time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    strftime(out, 32, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

char *report_envelope(const Report *r, size_t *len) {
    char id[33], at[32], install[64], event[1024];
    event_id(id);
    stamp(at);
    // The install id is a tag rather than a user: it says "this is the same
    // installation as that one" and nothing else, and rotating it is one flag.
    if (r->install && *r->install)
        snprintf(install, sizeof install, ",\"tandem.install\":\"%s\"", r->install);
    else
        install[0] = 0;
    int n = snprintf(event, sizeof event,
                     "{\"event_id\":\"%s\",\"timestamp\":\"%s\",\"platform\":\"native\","
                     "\"level\":\"fatal\",\"release\":\"tandem@%s\","
                     "\"sdk\":{\"name\":\"tandem-sentry\",\"version\":\"%s\"},"
                     "\"fingerprint\":[\"tandem\",\"fatal-fault\",\"%s\"],"
                     "\"tags\":{\"tandem.signal\":\"%s\"%s},"
                     "\"exception\":{\"values\":[{\"type\":\"%s\","
                     "\"value\":\"a fatal fault in a compiled tandem program\","
                     "\"mechanism\":{\"type\":\"tandem.fault\",\"handled\":false,"
                     "\"synthetic\":true}}]}}\n",
                     id, at, TANDEM_VERSION, TANDEM_VERSION, r->name, r->name, install,
                     r->name);
    if (n < 0 || (size_t)n >= sizeof event) return NULL;
    // Sentry's envelope: one header line for the envelope, one for the item,
    // then the event itself.
    char head[128];
    int h = snprintf(head, sizeof head, "{\"event_id\":\"%s\",\"sent_at\":\"%s\"}\n", id, at);
    if (h < 0 || (size_t)h >= sizeof head) return NULL;
    static const char item[] = "{\"type\":\"event\",\"content_type\":\"application/json\"}\n";
    size_t total = (size_t)h + sizeof item - 1 + (size_t)n;
    char *out = malloc(total + 1);
    if (!out) return NULL;
    memcpy(out, head, (size_t)h);
    memcpy(out + h, item, sizeof item - 1);
    memcpy(out + h + sizeof item - 1, event, (size_t)n);
    out[total] = 0;
    *len = total;
    return out;
}
