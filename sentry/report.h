// Tandem: what the crash reporter is allowed to say about a crash.
//
// Three files build one report. `main.c` reads the settings, the kill switch,
// the install id and the rate limit; `event.c` turns a fatal signal into a
// Sentry envelope from a closed set of fields; `send.c` hands the envelope to
// `curl` or writes it to a spool directory. Nothing here is compiled into
// Tandem itself: the compiler's whole share of this is the twenty lines in
// compiler/sentry.c that start this program when a program dies of a fault
// (see docs/sentry.md).
#ifndef TANDEM_REPORT_H
#define TANDEM_REPORT_H

// strndup, mkdtemp, gmtime_r and clock_gettime are POSIX, not ISO C, and this
// program is built with -std=c11. This has to come before the first system
// header, which is why every file here includes report.h first.
#define _POSIX_C_SOURCE 200809L

#include <stdbool.h>
#include <stddef.h>

// A crash, reduced to the few facts an event may carry: the signal, the name
// of it that tandem's own table gives, and the install id when there is one.
// There is no message, no path, no program output, no duration and no
// environment here to leak into an event.
typedef struct {
    int signal;         // the signal that killed the program, e.g. SIGSEGV
    const char *name;   // "SIGSEGV", from sig_name's table
    const char *install; // 16 random hex characters, or NULL
} Report;

// The name of a signal that is a fault, or NULL when the signal is not one: a
// program that ended itself with SIGTERM was not crashed.
const char *sig_name(int sig);

// A whole Sentry envelope, malloc'd, and its length in *len.
char *report_envelope(const Report *r, size_t *len);

// Where an envelope goes: the DSN's public key and endpoint, or a directory to
// write to instead of sending.
typedef struct {
    const char *key;      // the DSN's public key
    const char *endpoint; // the envelope URL
    const char *spool;    // a directory, or NULL to POST
} Transport;

// Delivers one envelope, retrying at most once. Prints at most one line on
// stderr, and only when every attempt failed.
bool report_deliver(const Transport *t, const char *envelope, size_t len,
                    const char *event_id);

#endif
