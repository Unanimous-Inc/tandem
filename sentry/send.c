// Tandem: where an envelope goes.
//
// Two destinations and no third. A spool directory takes the bytes and no
// socket is opened, which is what a machine with no network uses; otherwise
// `curl` is handed the envelope as a child process. Nothing here implements
// TLS, so neither Tandem nor this program links a networking library, and the
// DSN's key travels to curl on its standard input rather than its command
// line, where `ps` on a shared machine could read it.
//
// Delivery cannot make things worse. It has a ceiling (3 seconds to connect, 5
// in total), it is tried at most twice, it prints a failure as one line on
// stderr, and the process it describes is already dead: `tandem` starts this
// program and does not wait for it, so a slow or dead network cannot delay
// anything a person is doing.

#include "report.h"
#include "version.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

// Set for an attempt that is not the last one: a failure then is silent,
// because the retry may still work.
static bool quiet;

static void complain(const char *what) {
    if (quiet) return;
    fprintf(stderr, "tandem-sentry: the report was not sent (%s)\n", what);
}

// One line, because the program's output may still be arriving on that stream.
static void complain_text(const char *what, const char *text) {
    if (quiet) return;
    size_t n = strcspn(text, "\r\n");
    fprintf(stderr, "tandem-sentry: the report was not sent (%s: %.*s)\n", what,
            (int)n, text);
}

static bool put_file(const char *path, const char *data, size_t len) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return false;
    size_t done = 0;
    while (done < len) {
        ssize_t n = write(fd, data + done, len - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return false;
        }
        done += (size_t)n;
    }
    return close(fd) == 0;
}

static bool spool(const Transport *t, const char *envelope, size_t len,
                  const char *event_id) {
    if (mkdir(t->spool, 0700) != 0 && errno != EEXIST) {
        complain_text(t->spool, strerror(errno));
        return false;
    }
    char path[1024];
    int n = snprintf(path, sizeof path, "%s/%s.envelope", t->spool, event_id);
    if (n < 0 || (size_t)n >= sizeof path) {
        complain("the spool path is too long");
        return false;
    }
    if (!put_file(path, envelope, len)) {
        complain_text("could not write the envelope", strerror(errno));
        return false;
    }
    return true;
}

// Writes the config for one curl run and returns how much of `out` it used.
static size_t curl_config(const Transport *t, const char *body_path, char *out,
                          size_t cap) {
    int n = snprintf(out, cap,
                     "url = \"%s\"\n"
                     "request = \"POST\"\n"
                     "header = \"Content-Type: application/x-sentry-envelope\"\n"
                     "header = \"X-Sentry-Auth: Sentry sentry_version=7, "
                     "sentry_client=tandem-sentry/%s, sentry_key=%s\"\n"
                     "data-binary = \"@%s\"\n"
                     "connect-timeout = 3\n"
                     "max-time = 5\n"
                     "silent\n"
                     "show-error\n"
                     "output = \"/dev/null\"\n"
                     "write-out = \"%%{http_code}\"\n",
                     t->endpoint, TANDEM_VERSION, t->key, body_path);
    if (n < 0 || (size_t)n >= cap) return 0;
    return (size_t)n;
}

static bool post(const Transport *t, const char *envelope, size_t len) {
    // curl reads a body from a path, which also keeps a JSON body out of its
    // config parser. mkstemp creates the file 0600.
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    char body_path[1024];
    int n = snprintf(body_path, sizeof body_path, "%s/tandem-sentry-XXXXXX", tmp);
    if (n < 0 || (size_t)n >= sizeof body_path) {
        complain("the temporary directory path is too long");
        return false;
    }
    int fd = mkstemp(body_path);
    if (fd < 0) {
        complain_text("no temporary file", strerror(errno));
        return false;
    }
    close(fd);
    if (!put_file(body_path, envelope, len)) {
        complain_text("could not write the envelope", strerror(errno));
        unlink(body_path);
        return false;
    }

    char config[1024];
    size_t config_len = curl_config(t, body_path, config, sizeof config);
    if (config_len == 0) {
        complain("the DSN is too long for one request");
        unlink(body_path);
        return false;
    }

    int to_child[2], from_child[2], from_err[2];
    if (pipe(to_child) != 0 || pipe(from_child) != 0 || pipe(from_err) != 0) {
        complain_text("no pipe", strerror(errno));
        unlink(body_path);
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        complain_text("cannot fork", strerror(errno));
        unlink(body_path);
        return false;
    }
    if (pid == 0) {
        dup2(to_child[0], STDIN_FILENO);
        dup2(from_child[1], STDOUT_FILENO);
        dup2(from_err[1], STDERR_FILENO);
        close(to_child[0]);
        close(to_child[1]);
        close(from_child[0]);
        close(from_child[1]);
        close(from_err[0]);
        close(from_err[1]);
        signal(SIGPIPE, SIG_DFL);
        char *argv[] = {(char *)"curl", (char *)"--config", (char *)"-", NULL};
        execvp(argv[0], argv);
        _exit(127);
    }
    close(to_child[0]);
    close(from_child[1]);
    close(from_err[1]);
    size_t sent = 0;
    while (sent < config_len) {
        ssize_t w = write(to_child[1], config + sent, config_len - sent);
        if (w < 0) {
            if (errno == EINTR) continue;
            break;
        }
        sent += (size_t)w;
    }
    close(to_child[1]);

    char code[64] = {0}, err[512] = {0};
    // Both streams are read as they fill: curl's diagnostic can outgrow a pipe
    // while its answer is still unread.
    struct pollfd fds[2] = {{from_child[0], POLLIN, 0}, {from_err[0], POLLIN, 0}};
    size_t code_used = 0, err_used = 0;
    while (fds[0].fd >= 0 || fds[1].fd >= 0) {
        if (poll(fds, 2, 15000) <= 0) break;
        for (int i = 0; i < 2; i++) {
            if (fds[i].fd < 0 || !(fds[i].revents & (POLLIN | POLLHUP | POLLERR)))
                continue;
            char buf[256];
            ssize_t r = read(fds[i].fd, buf, sizeof buf);
            if (r > 0) {
                char *dst = i == 0 ? code : err;
                size_t *used = i == 0 ? &code_used : &err_used;
                size_t cap = i == 0 ? sizeof code : sizeof err;
                size_t take = (size_t)r;
                if (take > cap - 1 - *used) take = cap - 1 - *used;
                memcpy(dst + *used, buf, take);
                *used += take;
                dst[*used] = 0;
            } else {
                close(fds[i].fd);
                fds[i].fd = -1;
            }
        }
    }
    if (fds[0].fd >= 0) close(fds[0].fd);
    if (fds[1].fd >= 0) close(fds[1].fd);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    unlink(body_path);

    if (WIFEXITED(status) && WEXITSTATUS(status) == 127) {
        complain("curl is not installed");
        return false;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        if (err[0]) complain_text("curl", err);
        else complain("curl failed");
        return false;
    }
    if (code[0] != '2') {
        char what[80];
        snprintf(what, sizeof what, "Sentry answered %s", code[0] ? code : "nothing");
        complain(what);
        return false;
    }
    return true;
}

bool report_deliver(const Transport *t, const char *envelope, size_t len,
                    const char *event_id) {
    if (t->spool) return spool(t, envelope, len, event_id);
    if (!t->endpoint || !t->key) return false;
    // One retry, and no more: a report is not worth a third request or a
    // second delay.
    quiet = true;
    if (post(t, envelope, len)) return true;
    quiet = false;
    return post(t, envelope, len);
}
