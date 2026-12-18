// Tandem: the compiler's whole share of crash reporting (docs/sentry.md).
//
// The compiler is the only process that outlives a program's fatal fault: it
// forked the program, so it sees the signal in the wait status. That makes it
// the one place where tandem can notice a crash of its own runtime without a
// line of the runtime changing -- the program that died was compiled by this
// tree with this runtime, and the runtime's machine code is exactly what it
// would have been without any of this.
//
// Everything else lives in `tandem-sentry`, a separate program beside the
// compiler. This file starts it and does not wait for it: no pipe, no wait, no
// event built here, so a report cannot delay the compiler, change its output
// or outlive the crash's meaning.
//
// Reporting is off until an owner turns it on, so this starts nothing on a
// machine that has never opted in: no config file, no process. That is one
// stat() on a path, on a crash, and it is the whole cost of the integration
// being present and unused.
//
// Nothing here runs unless a program dies of a faulting signal either. A normal
// exit, a refused program, a warning and a failing test are all invisible.

#include "ast.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// The signals that mean the runtime hit something it could not handle. A
// program that ends itself with SIGTERM or SIGINT met somebody's decision and
// is not a crash.
static const char *fault_signal(int sig) {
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

// The reporter that belongs to this compiler: the one named by TANDEM_SENTRY_BIN
// when a test or a package puts it somewhere else, otherwise the one beside the
// executable, which is where `make SENTRY=1` puts it.
static bool reporter_binary(char *out, size_t cap) {
    const char *env = getenv("TANDEM_SENTRY_BIN");
    if (env && *env) {
        int n = snprintf(out, cap, "%s", env);
        if (n < 0 || (size_t)n >= cap) return false;
        return access(out, X_OK) == 0;
    }
    char exe[4096];
    if (!tandem_exe_path(exe, sizeof exe)) return false;
    char *slash = strrchr(exe, '/');
    if (!slash) return false;
    *slash = 0;
    int n = snprintf(out, cap, "%s/tandem-sentry", exe);
    if (n < 0 || (size_t)n >= cap) return false;
    return access(out, X_OK) == 0;
}

// Whether this machine has opted in. The reporter decides the rest -- the
// switch, the DSN, the rate limit -- from that same file; a config file that
// says `enabled = false` costs one process that exits at once, which is the
// cheapest way to keep the decision in one place.
static bool opted_in(void) {
    char path[1024];
    const char *config = getenv("TANDEM_SENTRY_CONFIG");
    if (config && *config) {
        int n = snprintf(path, sizeof path, "%s", config);
        return n > 0 && (size_t)n < sizeof path && access(path, R_OK) == 0;
    }
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    int n;
    if (xdg && *xdg)
        n = snprintf(path, sizeof path, "%s/tandem/sentry.conf", xdg);
    else if (home && *home)
        n = snprintf(path, sizeof path, "%s/.config/tandem/sentry.conf", home);
    else
        return false;
    return n > 0 && (size_t)n < sizeof path && access(path, R_OK) == 0;
}

// `raw` is the child's wait status, WIFSIGNALED and all.
void sentry_report_fault(int raw) {
    if (!WIFSIGNALED(raw)) return;
    int sig = WTERMSIG(raw);
    if (!fault_signal(sig)) return;
    // The cheap half of the kill switch, so an inert build starts no process
    // at all. The reporter itself also honours the config file's `enabled`.
    const char *off = getenv("TANDEM_SENTRY_OFF");
    if (off && *off) return;
    if (!opted_in()) return;
    char bin[4096];
    if (!reporter_binary(bin, sizeof bin)) return;
    char sigarg[16];
    snprintf(sigarg, sizeof sigarg, "%d", sig);
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        // Its own session: a ^C on the terminal reaches the compiler, not the
        // report that is already on its way.
        setsid();
        execl(bin, "tandem-sentry", "report", "--signal", sigarg, (char *)NULL);
        _exit(127);
    }
    // Deliberately not waited for. The child is reparented when this process
    // exits, which is the next thing that happens.
}
