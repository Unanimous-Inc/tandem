// Tandem: the crash reporter. See docs/sentry.md.
//
//   tandem-sentry report --signal <number>   one event for one fatal fault
//   tandem-sentry --rotate-install-id        a new install id, and nothing else
//   tandem-sentry --version
//
// The compiler starts `report` when the program it ran died of a faulting
// signal and does not wait for it (compiler/sentry.c), so nothing here runs
// before a crash and nothing here can delay a program. This program holds
// every decision the report needs: the switch, the DSN, the install id and the
// rate limit.
//
// Reporting is off until its owner turns it on: `enabled = true` and a `dsn` in
// the config file, and until both are there nothing is constructed, nothing is
// allocated and nothing is sent. A compiler that sends nothing until its owner
// says so is the version a developer does not resent being asked to install.

#include "report.h"
#include "version.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static const char *USAGE =
    "Usage: tandem-sentry report --signal <number>\n"
    "       tandem-sentry --rotate-install-id\n"
    "       tandem-sentry --version\n"
    "\n"
    "Reports one fatal fault to Sentry. Started by the compiler when a program\n"
    "it ran died of a faulting signal; there is no reason for a person to run\n"
    "it by hand except to test a change to it.\n"
    "\n"
    "Reporting is off until ~/.config/tandem/sentry.conf holds both\n"
    "'enabled = true' and a 'dsn'.\n"
    "\n"
    "Environment\n"
    "  TANDEM_SENTRY_OFF     any non-empty value turns reporting off\n"
    "  TANDEM_SENTRY_DSN     overrides the DSN; an empty value turns it off\n"
    "  TANDEM_SENTRY_CONFIG  a config file instead of ~/.config/tandem/sentry.conf\n"
    "  TANDEM_SENTRY_SPOOL   write envelopes to this directory instead of sending\n";

typedef struct {
    char *dsn; // NULL or empty until an owner gives one
    char *dir; // the config directory: the install id and the rate limit live here
    const char *spool;
    bool enabled;
} Settings;

const char *sig_name(int sig) {
    switch (sig) {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS: return "SIGBUS";
    case SIGILL: return "SIGILL";
    case SIGFPE: return "SIGFPE";
    case SIGABRT: return "SIGABRT";
    case SIGTRAP: return "SIGTRAP";
    default: return NULL;
    }
}

// ---- the config directory ----------------------------------------------

// The directory a config file, an install id and a rate-limit count live in.
// It is not created here: nothing is written until a report is actually being
// prepared, and a machine that never opts in gets no directory at all.
static char *config_dir(void) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    char path[1024];
    int n;
    if (xdg && *xdg)
        n = snprintf(path, sizeof path, "%s/tandem", xdg);
    else if (home && *home)
        n = snprintf(path, sizeof path, "%s/.config/tandem", home);
    else
        return NULL;
    if (n < 0 || (size_t)n >= sizeof path) return NULL;
    return strdup(path);
}

static bool make_dir(const char *dir) {
    return mkdir(dir, 0700) == 0 || errno == EEXIST;
}

// ---- settings -----------------------------------------------------------

// Reads `enabled` and `dsn` from the config file, if there is one.
static void read_config(const char *path, char **dsn, bool *enabled) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\n' || *p == 0) continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        char *key_end = eq;
        while (key_end > p && (key_end[-1] == ' ' || key_end[-1] == '\t')) key_end--;
        char *v = eq + 1;
        while (*v == ' ' || *v == '\t') v++;
        size_t n = strcspn(v, "\r\n");
        while (n > 0 && (v[n - 1] == ' ' || v[n - 1] == '\t')) n--;
        if (n >= 2 && ((v[0] == '"' && v[n - 1] == '"') || (v[0] == '\'' && v[n - 1] == '\''))) {
            v++;
            n -= 2;
        }
        if ((size_t)(key_end - p) == 3 && strncmp(p, "dsn", 3) == 0) {
            free(*dsn);
            *dsn = strndup(v, n);
        } else if ((size_t)(key_end - p) == 7 && strncmp(p, "enabled", 7) == 0) {
            *enabled = !(n == 5 && strncmp(v, "false", 5) == 0) &&
                       !(n == 2 && strncmp(v, "no", 2) == 0) &&
                       !(n == 1 && strncmp(v, "0", 1) == 0);
        }
    }
    fclose(f);
}

static void settings_load(Settings *s) {
    memset(s, 0, sizeof *s);
    s->enabled = false;
    s->dir = config_dir();
    const char *config = getenv("TANDEM_SENTRY_CONFIG");
    char path[1024];
    if (config && *config)
        snprintf(path, sizeof path, "%s", config);
    else if (s->dir)
        snprintf(path, sizeof path, "%s/sentry.conf", s->dir);
    else
        path[0] = 0;
    if (path[0]) read_config(path, &s->dsn, &s->enabled);
    // The environment wins over the file, and an empty variable is a DSN of
    // nothing: that is how a person turns a report off for one command.
    const char *dsn = getenv("TANDEM_SENTRY_DSN");
    if (dsn) {
        free(s->dsn);
        s->dsn = strdup(dsn);
    }
    const char *off = getenv("TANDEM_SENTRY_OFF");
    if (off && *off) s->enabled = false;
    const char *spool = getenv("TANDEM_SENTRY_SPOOL");
    s->spool = spool && *spool ? spool : NULL;
}

// Splits "<scheme>://<key>@<host>[:port][/prefix]/<project>" into the key and
// the envelope endpoint. Nothing here reaches the network, so a DSN for a host
// that does not exist is accepted and fails when the report is sent.
static bool parse_dsn(const char *dsn, char **key, char **endpoint) {
    const char *scheme_end = strstr(dsn, "://");
    if (!scheme_end) return false;
    size_t scheme_len = (size_t)(scheme_end - dsn);
    if (!((scheme_len == 4 && strncmp(dsn, "http", 4) == 0) ||
          (scheme_len == 5 && strncmp(dsn, "https", 5) == 0)))
        return false;
    const char *authority = scheme_end + 3;
    const char *slash = strchr(authority, '/');
    if (!slash) return false;
    const char *at = memchr(authority, '@', (size_t)(slash - authority));
    if (!at || at == authority || at + 1 == slash) return false;
    const char *host = at + 1;
    // A self-hosted DSN can carry a path prefix, so the project is the last
    // segment rather than the only one.
    size_t path_len = strlen(slash);
    while (path_len > 1 && slash[path_len - 1] == '/') path_len--;
    const char *project = NULL;
    for (size_t i = path_len; i > 0; i--) {
        if (slash[i - 1] == '/') {
            project = slash + i;
            break;
        }
    }
    if (!project || project >= slash + path_len) return false;
    size_t host_len = (size_t)(slash - host);
    size_t key_len = (size_t)(at - authority);
    size_t prefix_len = (size_t)(project - slash) - 1;
    size_t project_len = (size_t)(slash + path_len - project);
    size_t cap = scheme_len + host_len + prefix_len + project_len + 32;
    char *ep = malloc(cap);
    if (!ep) return false;
    snprintf(ep, cap, "%.*s://%.*s%.*s/api/%.*s/envelope/", (int)scheme_len, dsn,
             (int)host_len, host, (int)prefix_len, slash, (int)project_len, project);
    *key = strndup(authority, key_len);
    if (!*key) {
        free(ep);
        return false;
    }
    *endpoint = ep;
    return true;
}

// ---- the install id -----------------------------------------------------

#define INSTALL_LEN 16

static bool hex_of(const char *s, size_t n) {
    if (n != INSTALL_LEN) return false;
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return true;
}

// A random 16-character id, made from the kernel's entropy and from nothing
// else: not a host name, not a user, not a path, not a time. Rotating it is
// one flag, and it is what lets two crashes from one machine be told apart
// from two crashes on two machines.
static char *install_make(const char *dir) {
    unsigned char b[INSTALL_LEN / 2];
    bool ok = false;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        ok = read(fd, b, sizeof b) == (ssize_t)sizeof b;
        close(fd);
    }
    if (!ok) return NULL;
    static const char hex[] = "0123456789abcdef";
    char text[INSTALL_LEN + 2];
    for (size_t i = 0; i < sizeof b; i++) {
        text[i * 2] = hex[b[i] >> 4];
        text[i * 2 + 1] = hex[b[i] & 15];
    }
    text[INSTALL_LEN] = '\n';
    text[INSTALL_LEN + 1] = 0;
    if (!make_dir(dir)) return NULL;
    char path[1024];
    int n = snprintf(path, sizeof path, "%s/install-id", dir);
    if (n < 0 || (size_t)n >= sizeof path) return NULL;
    int out = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (out < 0) return NULL;
    ssize_t wrote = write(out, text, INSTALL_LEN + 1);
    close(out);
    if (wrote != INSTALL_LEN + 1) return NULL;
    text[INSTALL_LEN] = 0;
    return strdup(text);
}

static char *install_read(const char *dir) {
    char path[1024];
    int n = snprintf(path, sizeof path, "%s/install-id", dir);
    if (n < 0 || (size_t)n >= sizeof path) return NULL;
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    char line[64];
    char *got = fgets(line, sizeof line, f);
    fclose(f);
    if (!got) return NULL;
    size_t len = strcspn(got, "\r\n");
    if (!hex_of(got, len)) return NULL;
    got[len] = 0;
    return strdup(got);
}

// ---- the rate limit -----------------------------------------------------

// One report an hour and ten a day, counted in a file next to the install id.
// The slot is taken before the send, so a program that crashes in a loop
// cannot spend the project's quota faster than that, and a machine that cannot
// keep the count is a machine that sends nothing: an embedded key's containment
// is this limit, not secrecy.
#define RATE_HOUR 3600
#define RATE_DAY 10

static bool reserve_slot(const char *dir) {
    if (!make_dir(dir)) return false;
    char path[1024];
    int n = snprintf(path, sizeof path, "%s/sentry.state", dir);
    if (n < 0 || (size_t)n >= sizeof path) return false;
    long long last = 0, day = 0, count = 0;
    FILE *f = fopen(path, "r");
    if (f) {
        if (fscanf(f, "%lld %lld %lld", &last, &day, &count) != 3) {
            last = 0;
            day = 0;
            count = 0;
        }
        fclose(f);
    }
    long long now = (long long)time(NULL);
    long long today = now / 86400;
    if (last > 0 && now - last < RATE_HOUR) return false;
    if (day == today && count >= RATE_DAY) return false;
    if (day != today) count = 0;
    FILE *out = fopen(path, "w");
    if (!out) return false;
    fprintf(out, "%lld %lld %lld\n", now, today, count + 1);
    fclose(out);
    return true;
}

// ---- the report ---------------------------------------------------------

static bool event_id_of(const char *envelope, char id[33]) {
    static const char marker[] = "\"event_id\":\"";
    const char *at = strstr(envelope, marker);
    if (!at) return false;
    at += sizeof marker - 1;
    for (size_t i = 0; i < 32; i++)
        if (!at[i]) return false;
    memcpy(id, at, 32);
    id[32] = 0;
    return true;
}

static int report(const Settings *s, int sig) {
    const char *name = sig_name(sig);
    if (!name) return 0; // not a fatal fault: nothing to say
    if (!s->enabled) return 0;
    if (!s->dsn || !*s->dsn) return 0;
    if (!s->dir) return 0;
    char *key = NULL, *endpoint = NULL;
    if (!parse_dsn(s->dsn, &key, &endpoint)) {
        // No key here on purpose: the message is read by whoever runs the
        // program, and a DSN is not a thing to paste into a bug report.
        fprintf(stderr, "tandem-sentry: the configured DSN is not a Sentry DSN; nothing was sent\n");
        return 0;
    }
    int status = 0;
    char *install = NULL;
    if (!reserve_slot(s->dir)) {
        status = 0;
    } else {
        install = install_read(s->dir);
        if (!install) install = install_make(s->dir);
        Report r = {.signal = sig, .name = name, .install = install};
        size_t len = 0;
        char *envelope = report_envelope(&r, &len);
        char id[33];
        if (envelope && event_id_of(envelope, id)) {
            Transport t = {.key = key, .endpoint = endpoint, .spool = s->spool};
            report_deliver(&t, envelope, len, id);
        }
        free(envelope);
    }
    free(install);
    free(key);
    free(endpoint);
    return status;
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        printf("tandem-sentry %s\n", TANDEM_VERSION);
        return 0;
    }
    if (argc == 2 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0)) {
        fputs(USAGE, stdout);
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--rotate-install-id") == 0) {
        char *dir = config_dir();
        if (!dir) {
            fprintf(stderr, "tandem-sentry: no config directory to rotate in\n");
            return 1;
        }
        char path[1024];
        snprintf(path, sizeof path, "%s/install-id", dir);
        unlink(path);
        char *id = install_make(dir);
        free(dir);
        if (!id) {
            fprintf(stderr, "tandem-sentry: could not write a new install id\n");
            return 1;
        }
        printf("tandem-sentry: install id rotated to %s\n", id);
        free(id);
        return 0;
    }
    int sig = 0;
    if (argc == 4 && strcmp(argv[1], "report") == 0 && strcmp(argv[2], "--signal") == 0) {
        char *end = NULL;
        long v = strtol(argv[3], &end, 10);
        if (end && *end == 0 && v > 0 && v < 128) sig = (int)v;
    }
    if (sig == 0) {
        fputs(USAGE, stderr);
        return 2;
    }
    Settings s;
    settings_load(&s);
    int status = report(&s, sig);
    free(s.dsn);
    free(s.dir);
    return status;
}
