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
#include "builtins.h"
#include <termios.h>
#include <dirent.h>

int build_fast(const char *path, const char *out_path, const char *opt);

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
            status = build_fast(g_source_path, g_binary_path, "-O0");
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
    status = build_fast(g_source_path, g_binary_path, "-O0");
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

// ---- the history file ---------------------------------------------------
//
// Every command a terminal accepted is appended to a history file, and the
// next session reads it back so the arrows walk it. Nothing is written when
// input is not a terminal or when there is nowhere to write: a script that
// drives the REPL has its own history.

#define HISTORY_MAX 1000

typedef struct {
    char **items; // oldest first
    int len, cap;
    const char *path; // the file, or NULL when there is none
} History;

// $TANDEM_HISTORY when set, else the XDG state directory.
static const char *history_path(void) {
    const char *env = getenv("TANDEM_HISTORY");
    if (env && *env) return arena_strdup(env);
    const char *xdg = getenv("XDG_STATE_HOME");
    if (xdg && *xdg) return str_fmt("%s/tandem/repl-history", xdg);
    const char *home = getenv("HOME");
    if (!home || !*home) return NULL;
    return str_fmt("%s/.local/state/tandem/repl-history", home);
}

static void history_push(History *h, const char *line) {
    if (h->len == h->cap) {
        h->cap = h->cap ? h->cap * 2 : 32;
        h->items = (char **)realloc(h->items, (size_t)h->cap * sizeof *h->items);
        if (!h->items) fatal_error("out of memory");
    }
    h->items[h->len++] = arena_strdup(line);
}

static void history_load(History *h, const char *path) {
    h->path = path;
    if (!path) return;
    FILE *f = fopen(path, "r");
    if (!f) return;
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    while ((n = getline(&line, &cap, f)) >= 0) {
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (n > 0) history_push(h, line);
    }
    free(line);
    fclose(f);
    // The newest HISTORY_MAX entries are the ones a session walks.
    if (h->len > HISTORY_MAX) {
        int drop = h->len - HISTORY_MAX;
        memmove(h->items, h->items + drop, (size_t)HISTORY_MAX * sizeof *h->items);
        h->len = HISTORY_MAX;
    }
}

static void make_parent_dirs(const char *path) {
    char *copy = arena_strdup(path);
    for (char *p = copy + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        mkdir(copy, 0755);
        *p = '/';
    }
}

// Records a command that ran: in memory for this session, and appended to the
// file for the next one. A command equal to the newest entry is not written
// twice.
static void history_record(History *h, const char *line) {
    if (!*line) return;
    if (h->len > 0 && strcmp(h->items[h->len - 1], line) == 0) return;
    history_push(h, line);
    if (!h->path) return;
    make_parent_dirs(h->path);
    FILE *f = fopen(h->path, "a");
    if (!f) return;
    fputs(line, f);
    fputc('\n', f);
    fclose(f);
}

// ---- the terminal line editor -------------------------------------------
//
// On a terminal a line is read in raw mode and redrawn as keys arrive, so the
// cursor keys, tab completion, Ctrl-C and the arrow keys over history work.
// Off a terminal (a pipe, a script, a test) lines are read as they always
// were: straight from getline.

enum {
    KEY_UP = 0x100,
    KEY_DOWN,
    KEY_LEFT,
    KEY_RIGHT,
    KEY_HOME,
    KEY_END,
    KEY_DELETE,
};

typedef struct {
    char *text; // NUL-terminated, len bytes before the terminator
    size_t len, cap, cursor;
} Line;

static void line_clear(Line *l) {
    l->len = 0;
    l->cursor = 0;
    if (l->text) l->text[0] = 0;
}

static void line_set(Line *l, const char *s) {
    size_t n = strlen(s);
    if (n + 1 > l->cap) {
        l->cap = n + 16;
        l->text = (char *)realloc(l->text, l->cap);
        if (!l->text) fatal_error("out of memory");
    }
    memcpy(l->text, s, n + 1);
    l->len = n;
    l->cursor = n;
}

static void line_free(Line *l) {
    free(l->text);
    l->text = NULL;
    l->len = l->cap = l->cursor = 0;
}

static void line_insert(Line *l, char c) {
    if (l->len + 2 > l->cap) {
        l->cap = l->cap ? l->cap * 2 : 64;
        l->text = (char *)realloc(l->text, l->cap);
        if (!l->text) fatal_error("out of memory");
    }
    memmove(l->text + l->cursor + 1, l->text + l->cursor, l->len - l->cursor);
    l->text[l->cursor++] = c;
    l->len++;
    l->text[l->len] = 0;
}

// Removes the character before the cursor.
static void line_backspace(Line *l) {
    if (l->cursor == 0) return;
    memmove(l->text + l->cursor - 1, l->text + l->cursor, l->len - l->cursor);
    l->cursor--;
    l->len--;
    l->text[l->len] = 0;
}

// Removes the character under the cursor.
static void line_delete(Line *l) {
    if (l->cursor >= l->len) return;
    memmove(l->text + l->cursor, l->text + l->cursor + 1, l->len - l->cursor);
    l->len--;
    l->text[l->len] = 0;
}

static void redraw(const char *prompt, const Line *l) {
    Buf b;
    buf_init(&b);
    buf_str(&b, "\r");
    buf_str(&b, prompt);
    buf_add(&b, l->text ? l->text : "", l->len);
    buf_str(&b, "\x1b[K");
    if (l->cursor < l->len) buf_printf(&b, "\x1b[%zuD", l->len - l->cursor);
    fwrite(b.data ? b.data : "", 1, b.len, stdout);
    fflush(stdout);
    free(b.data);
}

// One key from the terminal: a byte, or one of the KEY_* codes when the byte
// was the start of an escape sequence. Returns -1 when the terminal closed.
static int read_key(int fd) {
    unsigned char c;
    ssize_t n;
    do n = read(fd, &c, 1);
    while (n < 0 && errno == EINTR);
    if (n != 1) return -1;
    if (c != 0x1b) return c;
    unsigned char b;
    do n = read(fd, &b, 1);
    while (n < 0 && errno == EINTR);
    if (n != 1) return 0x1b;
    if (b != '[' && b != 'O') return 0x1b;
    char param[8] = {0};
    int pn = 0;
    unsigned char f = 0;
    for (;;) {
        do n = read(fd, &f, 1);
        while (n < 0 && errno == EINTR);
        if (n != 1) return -1;
        if ((f >= 'A' && f <= 'Z') || f == '~') break;
        if (pn < 7) param[pn++] = (char)f;
    }
    switch (f) {
    case 'A': return KEY_UP;
    case 'B': return KEY_DOWN;
    case 'C': return KEY_RIGHT;
    case 'D': return KEY_LEFT;
    case 'H': return KEY_HOME;
    case 'F': return KEY_END;
    case '~':
        if (!strcmp(param, "1") || !strcmp(param, "7")) return KEY_HOME;
        if (!strcmp(param, "4") || !strcmp(param, "8")) return KEY_END;
        if (!strcmp(param, "3")) return KEY_DELETE;
        break;
    }
    return 0;
}

// ---- tab completion -----------------------------------------------------
//
// The word before the cursor is completed from what the session could mean by
// it: identifiers and keywords the session and this line already contain, the
// builtins and host namespaces the analyzer would resolve, or, when the word
// looks like a path (a slash, a leading . or ~, or inside a string literal),
// the files and directories it names. One match completes; several complete
// their longest common prefix, and a Tab with nothing more to add lists them.

typedef struct {
    char **items;
    int len, cap;
} Names;

static void names_add(Names *ns, const char *s) {
    if (!s || !*s) return;
    for (int i = 0; i < ns->len; i++)
        if (strcmp(ns->items[i], s) == 0) return;
    if (ns->len == ns->cap) {
        ns->cap = ns->cap ? ns->cap * 2 : 32;
        ns->items = (char **)realloc(ns->items, (size_t)ns->cap * sizeof *ns->items);
        if (!ns->items) fatal_error("out of memory");
    }
    ns->items[ns->len++] = arena_strdup(s);
}

static int names_cmp(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static bool is_ident_char(int c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '_' || c == '$';
}

static bool is_path_char(int c) {
    return is_ident_char(c) || c == '/' || c == '.' || c == '-' || c == '~';
}

// Every identifier-shaped run of characters in `text`.
static void add_words(Names *ns, const char *text) {
    if (!text) return;
    for (const char *p = text; *p;) {
        if (!is_ident_char((unsigned char)*p)) {
            p++;
            continue;
        }
        const char *start = p;
        while (is_ident_char((unsigned char)*p)) p++;
        names_add(ns, arena_strndup(start, (size_t)(p - start)));
    }
}

// Replaces the bytes [start, end) of the line with `with` and leaves the
// cursor after the inserted text.
static void line_replace(Line *l, size_t start, size_t end, const char *with) {
    size_t wl = strlen(with);
    size_t newlen = l->len - (end - start) + wl;
    if (newlen + 1 > l->cap) {
        l->cap = newlen + 16;
        l->text = (char *)realloc(l->text, l->cap);
        if (!l->text) fatal_error("out of memory");
    }
    memmove(l->text + start + wl, l->text + end, l->len - end);
    memcpy(l->text + start, with, wl);
    l->len = newlen;
    l->cursor = start + wl;
    l->text[l->len] = 0;
}

// Whether the cursor sits inside a double-quoted string literal: an odd number
// of unescaped quotes precedes it.
static bool inside_string(const Line *l) {
    bool open = false;
    for (size_t i = 0; i < l->cursor; i++) {
        if (l->text[i] == '\\' && i + 1 < l->cursor) {
            i++;
            continue;
        }
        if (l->text[i] == '"') open = !open;
    }
    return open;
}

// Offers sorted `matches` for the word [ws, cursor): inserts the one match,
// extends to the longest common prefix when that is longer than the word, and
// otherwise lists them. A completed file or identifier is followed by a space
// when `space` says the cursor is in running code rather than in a string.
static void offer(Line *l, size_t ws, Names *matches, bool space) {
    if (matches->len == 0) return;
    qsort(matches->items, (size_t)matches->len, sizeof *matches->items, names_cmp);
    if (matches->len == 1) {
        const char *m = matches->items[0];
        size_t n = strlen(m);
        if (space && (n == 0 || m[n - 1] != '/')) line_replace(l, ws, l->cursor, str_fmt("%s ", m));
        else line_replace(l, ws, l->cursor, m);
        return;
    }
    size_t common = strlen(matches->items[0]);
    for (int i = 1; i < matches->len; i++) {
        size_t j = 0;
        while (j < common && matches->items[i][j] == matches->items[0][j]) j++;
        common = j;
    }
    if (common > l->cursor - ws) {
        line_replace(l, ws, l->cursor, arena_strndup(matches->items[0], common));
        return;
    }
    fputs("\r\n", stdout);
    for (int i = 0; i < matches->len; i++)
        printf("%s%s", i ? "  " : "", matches->items[i]);
    fputs("\r\n", stdout);
    fflush(stdout);
}

// Completes a path-shaped word: directories get a trailing slash, so the next
// Tab continues inside them.
static void complete_path(Line *l, size_t ws, const char *word, bool quoted) {
    const char *slash = strrchr(word, '/');
    const char *dir = slash ? arena_strndup(word, (size_t)(slash - word) + 1) : "";
    const char *base = slash ? slash + 1 : word;
    char *open = *dir ? arena_strdup(dir) : arena_strdup(".");
    size_t ol = strlen(open);
    while (ol > 1 && open[ol - 1] == '/') open[--ol] = 0;
    DIR *d = opendir(open);
    if (!d) return;
    size_t blen = strlen(base);
    Names matches;
    memset(&matches, 0, sizeof matches);
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        if (base[0] != '.' && e->d_name[0] == '.') continue;
        if (strncmp(e->d_name, base, blen) != 0) continue;
        struct stat st;
        bool isdir = stat(str_fmt("%s/%s", open, e->d_name), &st) == 0 && S_ISDIR(st.st_mode);
        names_add(&matches, str_fmt("%s%s%s", dir, e->d_name, isdir ? "/" : ""));
    }
    closedir(d);
    offer(l, ws, &matches, !quoted);
    free(matches.items);
}

// Offers the word under the cursor.
static void complete(Line *l, const char *session) {
    size_t ws = l->cursor;
    while (ws > 0 && is_path_char((unsigned char)l->text[ws - 1])) ws--;
    char *word = arena_strndup(l->text + ws, l->cursor - ws);
    size_t wlen = strlen(word);
    if (wlen == 0) return;

    if (inside_string(l) || strchr(word, '/') || word[0] == '.' || word[0] == '~') {
        complete_path(l, ws, word, inside_string(l));
        return;
    }

    Names ns;
    memset(&ns, 0, sizeof ns);
    add_words(&ns, session);
    add_words(&ns, l->text);
    for (const char *const *k = lexer_keywords(); *k; k++) names_add(&ns, *k);
    for (const char *const *k = builtin_host_names(); *k; k++) names_add(&ns, *k);
    for (int i = 0; i < N_BUILTINS; i++) names_add(&ns, BUILTINS[i].name);

    Names matches;
    memset(&matches, 0, sizeof matches);
    for (int i = 0; i < ns.len; i++)
        if (strncmp(ns.items[i], word, wlen) == 0 && strlen(ns.items[i]) > wlen)
            names_add(&matches, ns.items[i]);
    free(ns.items);
    offer(l, ws, &matches, true);
    free(matches.items);
}

// Reads one line on the terminal. Returns its length, -2 when the line was
// abandoned with Ctrl-C, -1 at end of input, and -3 when the terminal could
// not be put into raw mode (the caller falls back to plain reading). Up and
// down walk the history: `at` starts past the newest entry, on the new line.
static int edit_line(const char *prompt, History *h, const char *session, Line *l) {
    int at = h->len;
    struct termios saved;
    if (tcgetattr(0, &saved) != 0) return -3;
    struct termios raw = saved;
    raw.c_iflag &= ~(tcflag_t)(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    raw.c_cflag |= CS8;
    raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN | ISIG);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    tcsetattr(0, TCSAFLUSH, &raw);

    line_clear(l);
    redraw(prompt, l);
    int result = 0;
    for (;;) {
        int k = read_key(0);
        if (k < 0) {
            result = -1;
            break;
        }
        if (k == '\r' || k == '\n') {
            fputs("\r\n", stdout);
            fflush(stdout);
            result = (int)l->len;
            break;
        }
        if (k == 3) { // Ctrl-C: abandon this line, keep the session
            fputs("^C\r\n", stdout);
            fflush(stdout);
            line_clear(l);
            result = -2;
            break;
        }
        if (k == 4) { // Ctrl-D: end of input on an empty line, else delete
            if (l->len == 0) {
                result = -1;
                break;
            }
            line_delete(l);
            redraw(prompt, l);
            continue;
        }
        if (k == 127 || k == 8) {
            line_backspace(l);
        } else if (k == KEY_LEFT) {
            if (l->cursor > 0) l->cursor--;
        } else if (k == KEY_RIGHT) {
            if (l->cursor < l->len) l->cursor++;
        } else if (k == KEY_HOME || k == 1) {
            l->cursor = 0;
        } else if (k == KEY_END || k == 5) {
            l->cursor = l->len;
        } else if (k == KEY_DELETE) {
            line_delete(l);
        } else if (k == 11) { // Ctrl-K: kill to the end of the line
            l->len = l->cursor;
            l->text[l->len] = 0;
        } else if (k == 21) { // Ctrl-U: kill to the start of the line
            memmove(l->text, l->text + l->cursor, l->len - l->cursor);
            l->len -= l->cursor;
            l->cursor = 0;
            l->text[l->len] = 0;
        } else if (k == 23) { // Ctrl-W: delete the word before the cursor
            size_t c = l->cursor;
            while (c > 0 && (l->text[c - 1] == ' ' || l->text[c - 1] == '\t')) c--;
            while (c > 0 && l->text[c - 1] != ' ' && l->text[c - 1] != '\t') c--;
            memmove(l->text + c, l->text + l->cursor, l->len - l->cursor);
            l->len -= l->cursor - c;
            l->cursor = c;
            l->text[l->len] = 0;
        } else if (k == 12) { // Ctrl-L: clear the screen and redraw
            fputs("\x1b[H\x1b[2J", stdout);
        } else if (k == KEY_UP || k == 16) {
            if (at > 0) {
                at--;
                line_set(l, h->items[at]);
            }
        } else if (k == KEY_DOWN || k == 14) {
            if (at < h->len) {
                at++;
                line_set(l, at == h->len ? "" : h->items[at]);
            }
        } else if (k == '\t') {
            complete(l, session);
        } else if (k >= 32 && k < 256) {
            line_insert(l, (char)k);
        }
        redraw(prompt, l);
    }
    tcsetattr(0, TCSAFLUSH, &saved);
    return result;
}

static const char *REPL_HELP =
    ":help     this message\n"
    ":reset    forget every declaration so far\n"
    ":reload   rebuild the cached session program from its source\n"
    ":history  list the commands of this session\n"
    ":quit     leave the session\n"
    "\n"
    "Each line is compiled together with everything before it, so declarations\n"
    "persist and an expression's value is printed. Side effects outside the\n"
    "process are repeated on later lines, because the session is replayed to\n"
    "rebuild the environment; keep them out of initialisers.\n"
    "\n"
    "On a terminal: Tab completes identifiers and file paths, up and down walk\n"
    "the history (kept in ~/.local/state/tandem/repl-history), and Ctrl-C\n"
    "abandons the line being typed.\n";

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
    History hist;
    memset(&hist, 0, sizeof hist);
    bool interactive = isatty(0);
    if (interactive) history_load(&hist, history_path());
    if (interactive) fputs("tandem repl -- :help for commands, :quit to leave\n", stdout);

    char *line = NULL;
    size_t cap = 0;
    Line edited;
    memset(&edited, 0, sizeof edited);
    for (;;) {
        char *body;
        if (interactive) {
            int got = edit_line("> ", &hist, s.session.data ? s.session.data : "", &edited);
            if (got == -1) break;
            if (got == -3) { // not a terminal after all: read plain lines
                interactive = false;
                continue;
            }
            if (got < 0) continue; // Ctrl-C abandoned the line
            body = edited.text;
        } else {
            ssize_t got = getline(&line, &cap, stdin);
            if (got < 0) break;
            while (got > 0 && (line[got - 1] == '\n' || line[got - 1] == '\r')) line[--got] = 0;
            body = line;
        }

        // Trim leading space only: the line is otherwise taken as typed.
        while (*body == ' ' || *body == '\t') body++;
        if (!*body) continue;

        if (strcmp(body, ":quit") == 0 || strcmp(body, ":q") == 0) break;
        // :quit is the one command that is not remembered: the next session
        // would recall it first, and no one means to re-run it.
        if (interactive) history_record(&hist, body);
        if (strcmp(body, ":help") == 0 || strcmp(body, ":h") == 0) {
            fputs(REPL_HELP, stdout);
            continue;
        }
        if (strcmp(body, ":history") == 0) {
            for (int i = 0; i < hist.len; i++)
                printf("%4d  %s\n", i + 1, hist.items[i]);
            continue;
        }
        if (strcmp(body, ":reset") == 0) {
            s.session.len = 0;
            s.lines = 0;
            continue;
        }
        if (strcmp(body, ":reload") == 0) {
            // Rebuild the session's program from its source: the cached binary
            // every line runs is removed and compiled again from what the
            // session has accepted, so a failure here is the session's state
            // reported before it is needed.
            if (s.lines == 0) {
                fputs("nothing to reload\n", stdout);
                continue;
            }
            unlink(g_binary_path);
            Buf source;
            buf_init(&source);
            buf_add(&source, s.session.data ? s.session.data : "", s.session.len);
            buf_char(&source, 0);
            int rc = compile_session(source.data, false);
            free(source.data);
            if (rc == 0)
                printf("reloaded %d line%s\n", s.lines, s.lines == 1 ? "" : "s");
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
    line_free(&edited);
    free(hist.items);
    free(s.session.data);
    unlink(g_source_path);
    unlink(g_binary_path);
    rmdir(dir);
    return 0;
}
