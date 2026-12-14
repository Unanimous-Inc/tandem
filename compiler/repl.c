// `tandem repl`: a line at a time, with a persistent environment.
//
// There is no interpreter in this compiler and this does not add one. What a
// line gets instead is the real pipeline: the session is kept as source, the
// line is appended to it, the whole thing is compiled to a temporary binary
// and run, and everything the session printed before the line was reached is
// discarded. That is why a declaration persists -- it is still there in the
// source the next line compiles -- and why the value of an expression is
// printed by the same formatter `println` uses.
//
// The cost is a compile per line, which the compiler's runtime cache keeps to
// roughly one clang invocation. The honest limitation, documented in the
// help text, is that side effects outside the process (a file written, a
// request sent) happen again on every later line, because the session is
// replayed to rebuild the environment.

#include "ast.h"

int build(const char *path, const char *out_path, const char *opt, bool keep, bool debug);

// Printed by the session program between the replay and the new line. The
// driver drops everything up to the last copy of it.
static const char MARKER[] = "@@tandem-repl@@";
static char g_source_path[PATH_MAX];
static char g_binary_path[PATH_MAX];

typedef struct {
    Buf session; // every line that compiled, in order
    int lines;
} Session;

static void write_text(const char *path, const char *data, size_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) fatal_error("repl: cannot write %s: %s", path, strerror(errno));
    if (len) fwrite(data, 1, len, f);
    fclose(f);
}

// Runs argv, capturing its standard output. Returns the exit status.
static int run_capture(char *const argv[], Buf *out) {
    int fds[2];
    if (pipe(fds) != 0) fatal_error("repl: cannot create a pipe: %s", strerror(errno));
    pid_t pid = fork();
    if (pid < 0) fatal_error("repl: cannot fork: %s", strerror(errno));
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1);
        close(fds[1]);
        execv(argv[0], argv);
        _exit(127);
    }
    close(fds[1]);
    char chunk[4096];
    ssize_t got;
    while ((got = read(fds[0], chunk, sizeof chunk)) > 0)
        buf_add(out, chunk, (size_t)got);
    close(fds[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) break;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

// Parses `source` and generates nothing. The parser reports a syntax error by
// unwinding, and `build` exits the process when any recovered error is left
// over, so a session asks the parser first and never hands a build a program
// it knows is broken.
static int silence_stderr(void) {
    fflush(stderr);
    int saved = dup(2);
    int devnull = open("/dev/null", O_WRONLY);
    if (devnull >= 0) {
        dup2(devnull, 2);
        close(devnull);
    }
    return saved;
}

static void restore_stderr(int saved) {
    fflush(stderr);
    if (saved >= 0) {
        dup2(saved, 2);
        close(saved);
    }
}

static bool repl_parses(const char *source) {
    g_parse_errors = 0;
    write_text(g_source_path, source, strlen(source));
    Program prog;
    memset(&prog, 0, sizeof prog);
    g_err_file = "repl";
    ErrFrame frame;
    bool ok = true;
    if (ERR_TRY(frame)) {
        ERR_END(frame);
        ok = false;
    } else {
        module_load(&prog, g_source_path, NULL, 0, 0);
        ERR_END(frame);
        if (g_parse_errors > 0) {
            g_parse_errors = 0;
            ok = false;
        }
    }
    return ok;
}

// Reports the diagnostic a failed parse or compile left behind.
static void report_saved_error(void) {
    if (g_err_line > 0)
        fprintf(stderr, "%d:%d: %s\n", g_err_line, g_err_col, g_err_msg);
    else
        fprintf(stderr, "%s\n", g_err_msg);
}

// Compiles `source` into the session's binary. Diagnostics go to `quiet_err`
// as a file when the caller wants to probe silently. Returns 0 on success.
static int compile_session(const char *source, bool quiet) {
    write_text(g_source_path, source, strlen(source));
    int status = 0;
    if (quiet) {
        int saved = silence_stderr();
        ErrFrame frame;
        if (ERR_TRY(frame)) {
            ERR_END(frame);
            status = 1;
        } else {
            status = build(g_source_path, g_binary_path, "-O1", false, false);
            ERR_END(frame);
        }
        restore_stderr(saved);
        return status;
    }
    ErrFrame frame;
    if (ERR_TRY(frame)) {
        ERR_END(frame);
        report_saved_error();
        return 1;
    }
    status = build(g_source_path, g_binary_path, "-O1", false, false);
    ERR_END(frame);
    return status;
}

// Prints whatever the program wrote after the last marker.
static void print_after_marker(Buf *out) {
    size_t mlen = sizeof MARKER - 1;
    size_t start = 0;
    for (size_t i = 0; i + mlen <= out->len; i++)
        if (memcmp(out->data + i, MARKER, mlen) == 0) start = i + mlen;
    while (start < out->len && out->data[start] == '\n') start++;
    if (start < out->len) fwrite(out->data + start, 1, out->len - start, stdout);
    fflush(stdout);
}

// The grammar requires a semicolon, and a session line is replayed as source,
// so `1 + 2` has to be stored as `1 + 2;` or the next line joins it.
static char *terminated(const char *body) {
    size_t n = strlen(body);
    while (n > 0 && (body[n - 1] == ' ' || body[n - 1] == '\t')) n--;
    if (n > 0 && body[n - 1] == ';') return arena_strndup(body, n);
    return str_fmt("%s;", body);
}

// An expression is a line the parser accepts inside `println(...)`., judged by asking the compiler: if it can
// be printed, it is one. A declaration or a statement cannot be.
// Parses the session with `body` as an expression. No code is generated: the
// answer only decides whether the value is printed, and asking the parser is
// free compared to the compile that follows.
static bool parses_as_expression(Session *s, const char *body) {
    Buf probe;
    buf_init(&probe);
    if (s->session.len) buf_add(&probe, s->session.data, s->session.len);
    buf_printf(&probe, "println(\"%s\");\n", MARKER);
    buf_printf(&probe, "println(%s);\n", body);
    buf_char(&probe, 0);
    // The parser reports a recovered syntax error as it goes. This is a
    // question, not a compile, so its answer must not reach the terminal:
    // the compile that follows reports the same line if it is really wrong.
    int saved = silence_stderr();
    bool ok = repl_parses(probe.data);
    restore_stderr(saved);
    free(probe.data);
    return ok;
}

// Compiles and runs the session with `body` at the end, printing what it
// produced. Returns false when the line did not compile, in which case the
// diagnostics have already been reported.
static bool evaluate(Session *s, const char *body, bool as_expression) {
    char *stmt = terminated(body);
    Buf program;
    buf_init(&program);
    if (s->session.len) buf_add(&program, s->session.data, s->session.len);
    buf_printf(&program, "println(\"%s\");\n", MARKER);
    if (as_expression) buf_printf(&program, "println(%s);\n", body);
    else buf_printf(&program, "%s\n", stmt);
    buf_char(&program, 0);

    int saved = silence_stderr();
    bool parsed = repl_parses(program.data);
    restore_stderr(saved);
    if (!parsed) {
        report_saved_error();
        free(program.data);
        return false;
    }
    if (compile_session(program.data, false) != 0) {
        free(program.data);
        return false;
    }
    Buf out;
    buf_init(&out);
    char *argv[] = {g_binary_path, NULL};
    run_capture(argv, &out);
    print_after_marker(&out);
    free(out.data);
    free(program.data);
    return true;
}

static const char *REPL_HELP =
    ":help    this message\n"
    ":reset   forget every declaration so far\n"
    ":quit    leave the session\n"
    "\n"
    "Each line is compiled together with everything before it, so declarations\n"
    "persist and an expression's value is printed. Side effects outside the\n"
    "process are repeated on later lines, because the session is replayed to\n"
    "rebuild the environment; keep them out of initialisers.\n";

int repl_command(void) {
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    char *dir = str_fmt("%s/tandem-repl-XXXXXX", tmp);
    if (!mkdtemp(dir)) fatal_error("repl: cannot create a temporary directory: %s",
                                   strerror(errno));
    snprintf(g_source_path, sizeof g_source_path, "%s/session.tdm", dir);
    snprintf(g_binary_path, sizeof g_binary_path, "%s/session", dir);

    Session s;
    memset(&s, 0, sizeof s);
    buf_init(&s.session);
    bool interactive = isatty(0);
    if (interactive) fputs("tandem repl -- :help for commands, :quit to leave\n", stdout);

    char *line = NULL;
    size_t cap = 0;
    for (;;) {
        if (interactive) {
            fputs(s.lines ? "> " : "> ", stdout);
            fflush(stdout);
        }
        ssize_t got = getline(&line, &cap, stdin);
        if (got < 0) break;
        while (got > 0 && (line[got - 1] == '\n' || line[got - 1] == '\r')) line[--got] = 0;

        // Trim leading space only: the line is otherwise taken as typed.
        char *body = line;
        while (*body == ' ' || *body == '\t') body++;
        if (!*body) continue;

        if (strcmp(body, ":quit") == 0 || strcmp(body, ":q") == 0) break;
        if (strcmp(body, ":help") == 0 || strcmp(body, ":h") == 0) {
            fputs(REPL_HELP, stdout);
            continue;
        }
        if (strcmp(body, ":reset") == 0) {
            s.session.len = 0;
            s.lines = 0;
            continue;
        }
        if (body[0] == ':') {
            fprintf(stderr, "unknown command %s (try :help)\n", body);
            continue;
        }

        // An expression is printed through println, which is the value
        // formatter; anything else runs as a statement and its own output is
        // the result.
        bool as_expression = parses_as_expression(&s, body);
        if (!evaluate(&s, body, as_expression)) continue;

        // Keep the line: the next evaluation replays it.
        if (s.session.len) buf_char(&s.session, '\n');
        buf_str(&s.session, terminated(body));
        s.lines++;
    }
    free(line);
    free(s.session.data);
    unlink(g_source_path);
    unlink(g_binary_path);
    rmdir(dir);
    return 0;
}
