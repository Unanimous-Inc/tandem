// The terminal as a grid: raw mode and the alternate screen, a cell framebuffer
// that is presented as a diff, and key events parsed out of the input bytes.
//
// The model is the one a terminal UI library has to provide, and it is the model
// OpenTUI's core provides: a retained screen of cells with a foreground and a
// background each, a frame that writes only the cells that changed, and input
// reported as a named event rather than as bytes. What this file does not do is
// lay anything out. Positions are cells the caller names, which is the smallest
// surface a program can build a box, a menu or an editor on.
//
// Two things are deliberately out of scope in this first version, and named here
// so nobody reads a missing feature as a bug: a wide character occupies one cell
// (a CJK glyph or an emoji will leave the columns after it blank instead of
// shifting them), and there is no mouse decoding. Both are additions beside this
// file rather than changes to it.
//
// The framebuffer is separate from the terminal on purpose. `present()` returns
// the bytes it wrote, and writes them only when a terminal is attached, so a
// test can assert a frame in a program that has no tty -- the same affordance
// OpenTUI ships as its test renderer.

#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

#include "tandem.h"

// Cell attributes, as the letters `tui.text` takes: b old, d dim, i italic,
// u underline, r reverse.
enum {
    TUI_BOLD = 1,
    TUI_DIM = 2,
    TUI_ITALIC = 4,
    TUI_UNDERLINE = 8,
    TUI_REVERSE = 16,
};

typedef struct {
    uint32_t cp;       // the cell's first code point, 0 for a blank
    uint32_t marks[4]; // combining marks drawn on top of it, in order
    uint8_t nmarks;
    uint8_t cont;      // the second half of a wide glyph: its leader draws it
    int16_t fg;        // 0..255, or -1 for the terminal's default
    int16_t bg;
    uint8_t attrs;
} TuiCell;

// One terminal per program: the attrs below are process-wide because there is
// one of them, and a second `tui.start()` reattaches rather than nesting.
static struct {
    bool attached;    // a tty is behind us and raw mode is installed
    bool started;     // start() ran, so stop() has something to undo
    bool saved_tty;   // `saved` holds the mode to restore
    bool mouse_on;    // mouse reporting is installed in the terminal
    struct termios saved;
    int cols, rows;
    int cursor_x, cursor_y; // -1 hides the cursor
    TuiCell *cur;           // the frame being drawn
    TuiCell *prev;          // the frame the terminal last received
    char *in;               // bytes read from the terminal and not parsed yet
    size_t in_len, in_cap;
} tuist = {.cols = 80, .rows = 24, .cursor_x = -1, .cursor_y = -1};

// The bytes that put a terminal back the way it was found: the three mouse
// reporting modes off, the attributes reset, the cursor shown again and the
// shell's own screen restored. The mouse half is a no-op in a terminal that was
// never asked for reports, and it is here unconditionally for the program that
// dies while reporting: the exit path used to leave the mode switched on, which
// is a shell that prints escape sequences on every move of the pointer.
//
// One string, because three places end a program -- `tui.stop()`,
// `tui.restore()` and the exit handler -- and three copies of a sequence is how
// they drift apart.
static const char TUI_RESTORE[] = "\x1b[?1000l\x1b[?1002l\x1b[?1006l\x1b[0m\x1b[?25h\x1b[?1049l";

static void tui_write_all(const char *p, size_t n) {
    size_t at = 0;
    while (at < n) {
        ssize_t w = write(STDOUT_FILENO, p + at, n - at);
        if (w < 0) {
            if (errno == EINTR) continue;
            break;
        }
        at += (size_t)w;
    }
}

// The terminal's own mode back, and the one flag that says a tty is behind us
// cleared, so a second restore writes nothing.
static void tui_release_tty(void) {
    if (tuist.saved_tty) {
        tcsetattr(STDIN_FILENO, TCSAFLUSH, &tuist.saved);
        tuist.saved_tty = false;
    }
    tuist.attached = false;
    tuist.started = false;
    tuist.mouse_on = false;
}

// Restores the terminal even when the program dies somewhere that never reached
// `tui.stop()`: a panic, an uncaught throw, an exit() from a host call. Without
// this a runtime error leaves the caller's shell in raw mode on the alternate
// screen, which reads as a hang.
static void tui_restore_at_exit(void) {
    if (tuist.attached) tui_write_all(TUI_RESTORE, sizeof TUI_RESTORE - 1);
    tui_release_tty();
}

static void tui_alloc(int cols, int rows) {
    size_t n = (size_t)cols * (size_t)rows;
    free(tuist.cur);
    free(tuist.prev);
    tuist.cur = (TuiCell *)calloc(n, sizeof(TuiCell));
    tuist.prev = (TuiCell *)calloc(n, sizeof(TuiCell));
    tuist.cols = cols;
    tuist.rows = rows;
    if (tuist.cur && tuist.prev) {
        for (size_t i = 0; i < n; i++) {
            tuist.cur[i].fg = -1;
            tuist.cur[i].bg = -1;
            tuist.prev[i].fg = -1;
            tuist.prev[i].bg = -1;
            tuist.prev[i].cp = 0xffffffffu; // nothing has been sent for this cell
        }
    }
}

// ---- arguments -----------------------------------------------------------

static void tui_need(int argc, int n, const char *call) {
    if (argc >= n) return;
    char buf[96];
    snprintf(buf, sizeof buf, "Type error: %s expects %d argument%s", call, n, n == 1 ? "" : "s");
    tandem_panic(buf, 0, 0);
}

static int tui_int(Value v, const char *call) {
    if (!is_num(v)) {
        char buf[128];
        snprintf(buf, sizeof buf, "Type error: %s expects a number, not %s", call,
                 tandem_value_type_name(v));
        tandem_panic(buf, 0, 0);
    }
    return (int)to_double(v);
}

static Str *tui_str(Value v, const char *call) {
    if (!is_str(v)) {
        char buf[128];
        snprintf(buf, sizeof buf, "Type error: %s expects a string, not %s", call,
                 tandem_value_type_name(v));
        tandem_panic(buf, 0, 0);
    }
    return str_view(v);
}

// A colour is a 256-colour index, or a negative number for the terminal default.
static int tui_colour(Value v, const char *call) {
    if (v == V_UNDEF) return -1;
    int c = tui_int(v, call);
    if (c < -1 || c > 255) {
        char buf[128];
        snprintf(buf, sizeof buf, "Type error: %s takes a colour 0..255, or -1 for the default", call);
        tandem_panic(buf, 0, 0);
    }
    return c;
}

static uint8_t tui_attrs(Value v, const char *call) {
    if (v == V_UNDEF) return 0;
    Str *s = tui_str(v, call);
    uint8_t out = 0;
    for (size_t i = 0; i < s->len; i++) {
        switch (s->data[i]) {
            case 'b': out |= TUI_BOLD; break;
            case 'd': out |= TUI_DIM; break;
            case 'i': out |= TUI_ITALIC; break;
            case 'u': out |= TUI_UNDERLINE; break;
            case 'r': out |= TUI_REVERSE; break;
            case ' ': break;
            default: {
                char buf[128];
                snprintf(buf, sizeof buf,
                         "Type error: %s takes attributes from \"bdiur\", and '%c' is not one",
                         call, s->data[i]);
                tandem_panic(buf, 0, 0);
            }
        }
    }
    return out;
}

// ---- drawing -------------------------------------------------------------

static TuiCell *tui_cell_at(int x, int y) {
    if (x < 0 || y < 0 || x >= tuist.cols || y >= tuist.rows || !tuist.cur) return NULL;
    return &tuist.cur[(size_t)y * (size_t)tuist.cols + (size_t)x];
}

static void tui_put(int x, int y, uint32_t cp, int fg, int bg, uint8_t attrs) {
    TuiCell *c = tui_cell_at(x, y);
    if (!c) return;
    c->cp = cp;
    c->nmarks = 0;
    c->cont = 0;
    c->fg = (int16_t)fg;
    c->bg = (int16_t)bg;
    c->attrs = attrs;
    // A narrow character written where a wide one stood leaves the wide glyph's
    // second half behind, and a stale half is a row off by one column. Clearing
    // it here is the same rule the library's canvas keeps, in the one place that
    // touches the framebuffer.
    TuiCell *right = tui_cell_at(x + 1, y);
    if (right && right->cont) {
        right->cont = 0;
        right->cp = ' ';
        right->nmarks = 0;
        right->fg = (int16_t)fg;
        right->bg = (int16_t)bg;
        right->attrs = attrs;
    }
}

// The second column of a wide glyph. It carries the cell's style so a repaint of
// the style alone reaches it, but it draws nothing: the leader's glyph already
// covers this column, and a terminal that was sent a second character here would
// put the rest of the row one column to the right.
static void tui_put_continuation(int x, int y, int fg, int bg, uint8_t attrs) {
    TuiCell *c = tui_cell_at(x, y);
    if (!c) return;
    c->cp = 0;
    c->nmarks = 0;
    c->cont = 1;
    c->fg = (int16_t)fg;
    c->bg = (int16_t)bg;
    c->attrs = attrs;
}

// A combining mark belongs to the cell it is drawn on, not to a cell of its own:
// it occupies no column, so it rides on the code point before it.
static void tui_put_mark(int x, int y, uint32_t cp) {
    TuiCell *c = tui_cell_at(x, y);
    if (!c || c->cont) return;
    if (c->nmarks >= 4) return;
    c->marks[c->nmarks++] = cp;
}

// Decodes one UTF-8 sequence. A malformed lead byte is drawn as the replacement
// character and consumes one byte, so a byte string a program built itself can
// never stop a frame from being drawn.
static size_t tui_utf8(const unsigned char *p, size_t n, uint32_t *cp) {
    if (n == 0) return 0;
    unsigned char b = p[0];
    size_t need;
    uint32_t v;
    if (b < 0x80) {
        *cp = b;
        return 1;
    } else if ((b & 0xe0) == 0xc0) {
        need = 1;
        v = b & 0x1fu;
    } else if ((b & 0xf0) == 0xe0) {
        need = 2;
        v = b & 0x0fu;
    } else if ((b & 0xf8) == 0xf0) {
        need = 3;
        v = b & 0x07u;
    } else {
        *cp = 0xfffd;
        return 1;
    }
    if (n < need + 1) {
        *cp = 0xfffd;
        return 1;
    }
    for (size_t i = 1; i <= need; i++) {
        if ((p[i] & 0xc0) != 0x80) {
            *cp = 0xfffd;
            return 1;
        }
        v = (v << 6) | (uint32_t)(p[i] & 0x3fu);
    }
    *cp = v;
    return need + 1;
}

static size_t tui_utf8_encode(uint32_t cp, char out[4]) {
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xc0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3f));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xe0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3f));
        out[2] = (char)(0x80 | (cp & 0x3f));
        return 3;
    }
    out[0] = (char)(0xf0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3f));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3f));
    out[3] = (char)(0x80 | (cp & 0x3f));
    return 4;
}

// A growable byte buffer for one frame's output.
typedef struct {
    char *data;
    size_t len, cap;
} TuiOut;

static void out_add(TuiOut *o, const char *p, size_t n) {
    if (o->len + n + 1 > o->cap) {
        size_t cap = o->cap ? o->cap : 256;
        while (cap < o->len + n + 1) cap *= 2;
        char *grown = (char *)realloc(o->data, cap);
        if (!grown) return;
        o->data = grown;
        o->cap = cap;
    }
    memcpy(o->data + o->len, p, n);
    o->len += n;
    o->data[o->len] = '\0';
}

static void out_printf(TuiOut *o, const char *fmt, int a, int b) {
    char buf[64];
    int n = snprintf(buf, sizeof buf, fmt, a, b);
    if (n > 0) out_add(o, buf, (size_t)n);
}

// Writes the escape that turns `was` into `now`. Attributes are re-stated from a
// reset because a terminal that has bold on and then is asked for dim keeps the
// bold; there is no SGR that says "only what I list".
static void out_style(TuiOut *o, TuiCell *now, TuiCell *was) {
    if (now->fg == was->fg && now->bg == was->bg && now->attrs == was->attrs) return;
    // Every style is stated from a reset: a terminal asked for dim while bold is
    // on keeps the bold, so there is no SGR that says "only what I list".
    out_add(o, "\x1b[0", 3);
    if (now->attrs & TUI_BOLD) out_add(o, ";1", 2);
    if (now->attrs & TUI_DIM) out_add(o, ";2", 2);
    if (now->attrs & TUI_ITALIC) out_add(o, ";3", 2);
    if (now->attrs & TUI_UNDERLINE) out_add(o, ";4", 2);
    if (now->attrs & TUI_REVERSE) out_add(o, ";7", 2);
    char buf[24];
    if (now->fg >= 0) {
        int n = snprintf(buf, sizeof buf, ";38;5;%d", (int)now->fg);
        out_add(o, buf, (size_t)n);
    }
    if (now->bg >= 0) {
        int n = snprintf(buf, sizeof buf, ";48;5;%d", (int)now->bg);
        out_add(o, buf, (size_t)n);
    }
    out_add(o, "m", 1);
}

// ---- the frame -----------------------------------------------------------

// Two cells are the same when everything the terminal would be sent about them
// is the same: the leading code point, the marks riding on it, whether it is the
// second half of a wide glyph, and the style.
static bool tui_cell_same(const TuiCell *a, const TuiCell *b) {
    if (a->cp != b->cp || a->cont != b->cont || a->nmarks != b->nmarks) return false;
    if (a->fg != b->fg || a->bg != b->bg || a->attrs != b->attrs) return false;
    for (int i = 0; i < a->nmarks; i++) {
        if (a->marks[i] != b->marks[i]) return false;
    }
    return true;
}

static Value tui_present(void) {
    TuiOut body = {0};
    // The style the terminal is in *now*, carried across the frame: a run of
    // coloured text is one SGR at its start, not one per cell. Each frame ends
    // with a reset, so the frame starts in the terminal's default.
    TuiCell style_now = {.cp = 0, .fg = -1, .bg = -1, .attrs = 0};
    for (int y = 0; y < tuist.rows; y++) {
        int x = 0;
        while (x < tuist.cols) {
            TuiCell *now = &tuist.cur[(size_t)y * (size_t)tuist.cols + (size_t)x];
            TuiCell *was = &tuist.prev[(size_t)y * (size_t)tuist.cols + (size_t)x];
            if (tui_cell_same(now, was)) {
                x++;
                continue;
            }
            // One cursor move per run of changed cells, not per cell: a row that
            // changed twice writes two moves and the text between them.
            out_printf(&body, "\x1b[%d;%dH", y + 1, x + 1);
            for (; x < tuist.cols; x++) {
                now = &tuist.cur[(size_t)y * (size_t)tuist.cols + (size_t)x];
                was = &tuist.prev[(size_t)y * (size_t)tuist.cols + (size_t)x];
                if (tui_cell_same(now, was)) break;
                out_style(&body, now, &style_now);
                style_now.attrs = now->attrs;
                style_now.fg = now->fg;
                style_now.bg = now->bg;
                // A wide glyph is drawn by its first column and covers its
                // second, so the second half sends nothing — the terminal's
                // cursor already moved past that column.
                if (!now->cont) {
                    char utf[4];
                    size_t drawn = tui_utf8_encode(now->cp ? now->cp : ' ', utf);
                    out_add(&body, utf, drawn);
                    for (int m = 0; m < now->nmarks; m++) {
                        size_t mark = tui_utf8_encode(now->marks[m], utf);
                        out_add(&body, utf, mark);
                    }
                }
                *was = *now;
            }
        }
    }

    // A frame in which nothing moved writes nothing at all: a loop that presents
    // ten times a second on a screen that is not changing sends no bytes.
    if (body.len == 0) {
        free(body.data);
        return tandem_str_new("", 0);
    }

    TuiOut o = {0};
    if (tuist.cursor_x < 0 || tuist.cursor_y < 0) {
        out_add(&o, "\x1b[?25l", 6); // the cursor belongs to `tui.cursor`, not the terminal
    }
    out_add(&o, body.data, body.len);
    out_add(&o, "\x1b[0m", 4);
    if (tuist.cursor_x >= 0 && tuist.cursor_y >= 0) {
        out_printf(&o, "\x1b[%d;%dH", tuist.cursor_y + 1, tuist.cursor_x + 1);
        out_add(&o, "\x1b[?25h", 6);
    }
    free(body.data);

    if (tuist.attached) {
        size_t off = 0;
        while (off < o.len) {
            ssize_t w = write(STDOUT_FILENO, o.data + off, o.len - off);
            if (w < 0) {
                if (errno == EINTR) continue;
                break;
            }
            off += (size_t)w;
        }
    }
    Value r = tandem_str_new(o.data ? o.data : "", o.len);
    free(o.data);
    return r;
}

// ---- input ---------------------------------------------------------------

static void tui_push(const char *p, size_t n) {
    if (tuist.in_len + n + 1 > tuist.in_cap) {
        size_t cap = tuist.in_cap ? tuist.in_cap : 256;
        while (cap < tuist.in_len + n + 1) cap *= 2;
        char *grown = (char *)realloc(tuist.in, cap);
        if (!grown) return;
        tuist.in = grown;
        tuist.in_cap = cap;
    }
    memcpy(tuist.in + tuist.in_len, p, n);
    tuist.in_len += n;
}

// Reads what the terminal has. Returns false when the read failed in a way that
// means there is nothing coming (a closed stdin, or the timeout ran out).
static bool tui_read(int timeout_ms) {
    struct pollfd p = {.fd = STDIN_FILENO, .events = POLLIN};
    int ready = poll(&p, 1, timeout_ms);
    if (ready <= 0) return false;
    char buf[256];
    ssize_t n = read(STDIN_FILENO, buf, sizeof buf);
    if (n <= 0) return false;
    tui_push(buf, (size_t)n);
    return true;
}

static void tui_consume(size_t n) {
    if (n >= tuist.in_len) {
        tuist.in_len = 0;
        return;
    }
    memmove(tuist.in, tuist.in + n, tuist.in_len - n);
    tuist.in_len -= n;
}

typedef struct {
    const char *name;
    const char *sequence;
    size_t raw_len;
    bool ctrl, shift, meta;
    bool mouse;      // a pointer report, not a key
    bool pressed;    // the button went down (M) rather than up (m)
    int button;      // 0 left, 1 middle, 2 right, 64 wheel up, 65 wheel down
    int x, y;        // the cell the pointer is over, counted from 1
} TuiKey;

// The name of a key that is one character: letters, digits and punctuation are
// themselves, so a program compares `key.name === "q"` and `key.name === "space"`
// rather than guessing at a spelling.
static const char *tui_char_name(uint32_t cp) {
    static char buf[8];
    size_t n = tui_utf8_encode(cp, buf);
    if (n == 1) {
        if (cp == ' ') return "space";
        buf[1] = 0;
        return buf;
    }
    buf[n] = 0;
    return buf;
}

// Parses one event from `p` without touching the queue. Returns the bytes it
// used, or 0 when the bytes are the start of a sequence whose end has not
// arrived yet -- a caller that knows no more is coming can read those as an
// escape, which has no ending byte of its own.
static size_t tui_parse(const char *buf, size_t n, TuiKey *k) {
    const unsigned char *p = (const unsigned char *)buf;
    if (n == 0) return 0;
    memset(k, 0, sizeof *k);

    if (p[0] == 0x1b) {
        if (n == 1) return 0;
        if (p[1] == '[' || p[1] == 'O') {
            size_t i = 2;
            while (i < n && !(p[i] >= 0x40 && p[i] <= 0x7e)) i++;
            if (i >= n) return 0;
            char final = (char)p[i];
            size_t used = i + 1;
            // SGR mouse reporting: CSI < b ; x ; y M (press) or m (release).
            if (p[2] == '<' && (final == 'M' || final == 'm') && i > 3) {
                int vals[3] = {0, 0, 0};
                int which = 0;
                int cur = 0;
                for (size_t j = 3; j < i; j++) {
                    if (p[j] >= '0' && p[j] <= '9') {
                        cur = cur * 10 + (p[j] - '0');
                    } else if (p[j] == ';') {
                        if (which < 3) vals[which] = cur;
                        which++;
                        cur = 0;
                    }
                }
                if (which < 3) vals[which] = cur;
                k->name = "mouse";
                k->mouse = true;
                k->pressed = final == 'M';
                k->button = vals[0] & ~(4 | 8 | 16);
                k->shift = (vals[0] & 4) != 0;
                k->meta = (vals[0] & 8) != 0;
                k->ctrl = (vals[0] & 16) != 0;
                k->x = vals[1];
                k->y = vals[2];
                k->raw_len = used;
                return used;
            }
            if (p[1] == 'O') {
                switch (final) {
                    case 'A': k->name = "up"; break;
                    case 'B': k->name = "down"; break;
                    case 'C': k->name = "right"; break;
                    case 'D': k->name = "left"; break;
                    case 'H': k->name = "home"; break;
                    case 'F': k->name = "end"; break;
                    case 'P': k->name = "f1"; break;
                    case 'Q': k->name = "f2"; break;
                    case 'R': k->name = "f3"; break;
                    case 'S': k->name = "f4"; break;
                    default: k->name = "unknown"; break;
                }
                k->raw_len = used;
                return used;
            }
            // CSI <p1> ; <p2> <final>: the second parameter is the modifier,
            // one past a bitfield (1 shift, 2 alt, 4 ctrl), so ctrl-left is
            // `CSI 1 ; 5 D`. Dropping the parameters read that as a plain left.
            int params[4] = {0, 0, 0, 0};
            int count = 0;
            int cur = 0;
            for (size_t j = 2; j < i; j++) {
                if (p[j] >= '0' && p[j] <= '9') {
                    cur = cur * 10 + (p[j] - '0');
                } else if (p[j] == ';' || p[j] == ':') {
                    if (count < 4) params[count] = cur;
                    count++;
                    cur = 0;
                } else {
                    count = 4;  // not a parameter list; leave the modifiers alone
                    break;
                }
            }
            if (count < 4) {
                params[count] = cur;
                count++;
            }
            if (count >= 2 && params[1] > 1) {
                int mod = params[1] - 1;
                k->shift = (mod & 1) != 0;
                k->meta = (mod & 2) != 0;
                k->ctrl = (mod & 4) != 0;
            }
            if (final == 'Z') {
                k->name = "tab";
                k->shift = true;
            } else if (final >= 'A' && final <= 'D') {
                k->name = final == 'A' ? "up" : final == 'B' ? "down"
                         : final == 'C' ? "right" : "left";
            } else if (final == 'H') {
                k->name = "home";
            } else if (final == 'F') {
                k->name = "end";
            } else if (final == '~') {
                // The first parameter names the key; `CSI 3 ; 5 ~` is ctrl-delete
                // and the `5` is a modifier, not a digit of the name.
                int num = params[0];
                switch (num) {
                    case 1: case 7: k->name = "home"; break;
                    case 2: k->name = "insert"; break;
                    case 3: k->name = "delete"; break;
                    case 4: case 8: k->name = "end"; break;
                    case 5: k->name = "pageup"; break;
                    case 6: k->name = "pagedown"; break;
                    case 11: k->name = "f1"; break;
                    case 12: k->name = "f2"; break;
                    case 13: k->name = "f3"; break;
                    case 14: k->name = "f4"; break;
                    case 15: k->name = "f5"; break;
                    case 17: k->name = "f6"; break;
                    case 18: k->name = "f7"; break;
                    case 19: k->name = "f8"; break;
                    case 20: k->name = "f9"; break;
                    case 21: k->name = "f10"; break;
                    case 23: k->name = "f11"; break;
                    case 24: k->name = "f12"; break;
                    default: k->name = "unknown"; break;
                }
            } else {
                k->name = "unknown";
            }
            k->raw_len = used;
            return used;
        }
        // Escape followed by something else is that key with the meta modifier,
        // which is what a terminal without the Kitty protocol reports for Alt.
        TuiKey rest;
        size_t used = tui_parse(buf + 1, n - 1, &rest);
        if (used == 0) return 0;
        *k = rest;
        k->meta = true;
        k->raw_len = used + 1;
        return k->raw_len;
    }

    if (p[0] == '\r' || p[0] == '\n') {
        k->name = "return";
        k->raw_len = 1;
        return 1;
    }
    if (p[0] == '\t') {
        k->name = "tab";
        k->raw_len = 1;
        return 1;
    }
    if (p[0] == 0x7f || p[0] == 0x08) {
        k->name = "backspace";
        k->raw_len = 1;
        return 1;
    }
    if (p[0] < 0x20) {
        // ctrl-a through ctrl-z, with ctrl-space as NUL. The keys that are a
        // special key in their own right -- tab, return, escape -- are handled
        // above, so what is left is a control letter.
        static const char letters[] = "abcdefghijklmnopqrstuvwxyz";
        k->name = tui_char_name(p[0] == 0 ? ' ' : (uint32_t)letters[(p[0] - 1) % 26]);
        k->ctrl = true;
        k->raw_len = 1;
        return 1;
    }

    uint32_t cp = 0;
    size_t used = tui_utf8(p, n, &cp);
    k->name = tui_char_name(cp);
    k->sequence = k->name;
    k->raw_len = used;
    return used;
}

static Value tui_key_value(TuiKey *k, const char *raw, size_t raw_len) {
    const char *name = k->name ? k->name : "unknown";
    Value o = tandem_objmap_new();
    tandem_objmap_set(o, "name", tandem_str_new(name, strlen(name)));
    tandem_objmap_set(o, "sequence",
                      tandem_str_new(k->sequence ? k->sequence : raw, k->sequence ? strlen(k->sequence) : raw_len));
    tandem_objmap_set(o, "raw", tandem_str_new(raw, raw_len));
    tandem_objmap_set(o, "ctrl", k->ctrl ? V_TRUE : V_FALSE);
    tandem_objmap_set(o, "shift", k->shift ? V_TRUE : V_FALSE);
    tandem_objmap_set(o, "meta", k->meta ? V_TRUE : V_FALSE);
    tandem_objmap_set(o, "eventType", tandem_str_new("press", 5));
    if (k->mouse) {
        tandem_objmap_set(o, "button", from_double((double)k->button));
        tandem_objmap_set(o, "x", from_double((double)k->x));
        tandem_objmap_set(o, "y", from_double((double)k->y));
        tandem_objmap_set(o, "pressed", k->pressed ? V_TRUE : V_FALSE);
        const char *kind = k->pressed ? "press" : "release";
        tandem_objmap_set(o, "eventType", tandem_str_new(kind, strlen(kind)));
    }
    return o;
}

// One event, or null when the wait ran out. Bytes that arrived without a tty --
// `tui.feed` -- are parsed until they run out and then the answer is null, so a
// program that drains a paste does not block.
static Value tui_next_key(int timeout) {
    for (;;) {
        if (tuist.in_len > 0) {
            TuiKey k;
            size_t used = tui_parse(tuist.in, tuist.in_len, &k);
            if (used > 0) {
                Value v = tui_key_value(&k, tuist.in, used);
                tui_consume(used);
                return v;
            }
            // A sequence whose end has not arrived. A lone escape is decided
            // here, because no byte ever ends one: give the rest 30 ms, then
            // read it as the escape key.
            if (tuist.in_len == 1 && tuist.in[0] == 0x1b) {
                if (!tuist.attached || !tui_read(30) || tuist.in_len == 1) {
                    TuiKey esc;
                    memset(&esc, 0, sizeof esc);
                    esc.name = "escape";
                    Value v = tui_key_value(&esc, tuist.in, 1);
                    tui_consume(1);
                    return v;
                }
                continue;
            }
            if (!tuist.attached) return V_NULL;
            if (!tui_read(timeout < 0 || timeout > 30 ? 30 : timeout)) return V_NULL;
            continue;
        }
        if (!tuist.attached) return V_NULL;
        if (!tui_read(timeout)) return V_NULL;
    }
}

// ---- the text input -------------------------------------------------------

// A single-line text field is the first widget with state of its own: the text
// that was typed, the caret inside it, the placeholder that shows while it is
// empty and the mask that hides what was typed. The state lives in an object
// that `tui.input()` answers, not in the runtime, because a form has more than
// one field and a second field is a second object, not a second terminal.
//
// The object is a plain record, so a program reads and writes it the way it
// reads any record: `field.value`, `field.cursor`, `field.focused`.
//
//   value        string  what was typed
//   cursor       number  a byte offset into `value`, always on a character
//   placeholder  string  drawn while the value is empty
//   mask         string  when non-empty, the character drawn in place of every
//                        character of the value
//   fitted       number  how far the text has scrolled to keep the caret in
//                        the box, a byte offset into `value`
//   focused      boolean whether this is the field the keys go to

static Str *input_str(Value f, const char *key) {
    Value v = tandem_objmap_get(f, key, 0, 0);
    return is_str(v) ? str_view(v) : NULL;
}

static double input_num(Value f, const char *key, double fallback) {
    Value v = tandem_objmap_get(f, key, 0, 0);
    return is_num(v) ? to_double(v) : fallback;
}

static bool input_is(Str *s, const char *lit) {
    size_t n = strlen(lit);
    return s && s->len == n && memcmp(s->data, lit, n) == 0;
}

// `tui.input(options?)` -- a field: `{ value?, placeholder?, mask? }`.
static Value tui_input_new(Value opts) {
    Str *value = NULL, *placeholder = NULL, *mask = NULL;
    if (opts != V_UNDEF) {
        if (!is_objmap(opts)) {
            tandem_panic("Type error: tui.input takes an options object", 0, 0);
        }
        value = input_str(opts, "value");
        placeholder = input_str(opts, "placeholder");
        mask = input_str(opts, "mask");
    }
    Value f = tandem_objmap_new();
    tandem_objmap_set(f, "value", tandem_str_new(value ? value->data : "", value ? value->len : 0));
    tandem_objmap_set(f, "cursor", from_double((double)(value ? value->len : 0)));
    tandem_objmap_set(f, "placeholder",
                      tandem_str_new(placeholder ? placeholder->data : "", placeholder ? placeholder->len : 0));
    tandem_objmap_set(f, "mask", tandem_str_new(mask ? mask->data : "", mask ? mask->len : 0));
    tandem_objmap_set(f, "fitted", from_double(0));
    tandem_objmap_set(f, "focused", V_FALSE);
    return f;
}

// The byte offset of the character before `at`, and of the one at `at`: a
// character may be several bytes, and a caret that landed inside one would
// split it in half.
static size_t input_before(const unsigned char *s, size_t at) {
    if (at == 0) return 0;
    size_t i = at - 1;
    while (i > 0 && (s[i] & 0xc0) == 0x80) i--;
    return i;
}

static size_t input_after(const unsigned char *s, size_t len, size_t at) {
    if (at >= len) return len;
    size_t i = at + 1;
    while (i < len && (s[i] & 0xc0) == 0x80) i++;
    return i;
}

// A word is a run of bytes that are not spaces: a run of spaces before the
// caret belongs to the word in front of it, so ctrl-w after `add ` takes the
// space too rather than leaving it behind.
static size_t input_word_before(const unsigned char *s, size_t at) {
    size_t i = at;
    while (i > 0 && s[i - 1] == ' ') i--;
    while (i > 0 && s[i - 1] != ' ') i--;
    return i;
}

static size_t input_word_after(const unsigned char *s, size_t len, size_t at) {
    size_t i = at;
    while (i < len && s[i] == ' ') i++;
    while (i < len && s[i] != ' ') i++;
    return i;
}

// Drops the bytes `from`..`to` of the value, writes `add` in their place and
// leaves the caret at `caret`.
static void input_edit(Value f, const unsigned char *data, size_t len, size_t from, size_t to,
                       const char *add, size_t add_len, size_t caret) {
    size_t keep = len - (to - from);
    char *buf = (char *)malloc(keep + add_len + 1);
    if (!buf) tandem_panic("Out of memory: tui.input", 0, 0);
    memcpy(buf, data, from);
    memcpy(buf + from, add, add_len);
    memcpy(buf + from + add_len, data + to, len - to);
    buf[keep + add_len] = '\0';
    tandem_objmap_set(f, "value", tandem_str_new(buf, keep + add_len));
    tandem_objmap_set(f, "cursor", from_double((double)caret));
    free(buf);
}

// `tui.inputKey(field, key)` -- one key event, as `tui.key()` answers it, fed
// into the field. It answers true when the field took the key and false when
// it did not, so a screen keeps Enter, Tab and Escape for what it means them to
// do; an unfocused field takes nothing.
static Value tui_input_key(Value fv, Value kv) {
    if (!is_objmap(fv)) {
        tandem_panic("Type error: tui.inputKey takes a field from tui.input", 0, 0);
    }
    if (!is_objmap(kv)) {
        tandem_panic("Type error: tui.inputKey takes a key event from tui.key", 0, 0);
    }
    if (!tandem_truthy(tandem_objmap_get(fv, "focused", 0, 0))) return V_FALSE;

    Str *val = input_str(fv, "value");
    const unsigned char *data = (const unsigned char *)(val ? val->data : "");
    size_t len = val ? val->len : 0;
    size_t cur = (size_t)input_num(fv, "cursor", (double)len);
    if (cur > len) cur = len;

    Str *name = input_str(kv, "name");
    bool ctrl = tandem_truthy(tandem_objmap_get(kv, "ctrl", 0, 0));
    bool meta = tandem_truthy(tandem_objmap_get(kv, "meta", 0, 0));

    if (meta) return V_FALSE;
    if (ctrl) {
        // ctrl-left and ctrl-right step a word, and ctrl-w (or ctrl-backspace,
        // which is the same key on a terminal that reports it) deletes the word
        // before the caret.
        if (input_is(name, "left")) {
            tandem_objmap_set(fv, "cursor", from_double((double)input_word_before(data, cur)));
            return V_TRUE;
        }
        if (input_is(name, "right")) {
            tandem_objmap_set(fv, "cursor", from_double((double)input_word_after(data, len, cur)));
            return V_TRUE;
        }
        if (input_is(name, "w") || input_is(name, "backspace")) {
            size_t from = input_word_before(data, cur);
            if (from < cur) input_edit(fv, data, len, from, cur, "", 0, from);
            return V_TRUE;
        }
        return V_FALSE;
    }

    if (input_is(name, "left")) {
        tandem_objmap_set(fv, "cursor", from_double((double)input_before(data, cur)));
        return V_TRUE;
    }
    if (input_is(name, "right")) {
        tandem_objmap_set(fv, "cursor", from_double((double)input_after(data, len, cur)));
        return V_TRUE;
    }
    if (input_is(name, "home")) {
        tandem_objmap_set(fv, "cursor", from_double(0));
        return V_TRUE;
    }
    if (input_is(name, "end")) {
        tandem_objmap_set(fv, "cursor", from_double((double)len));
        return V_TRUE;
    }
    if (input_is(name, "backspace")) {
        size_t from = input_before(data, cur);
        if (from < cur) input_edit(fv, data, len, from, cur, "", 0, from);
        return V_TRUE;
    }
    if (input_is(name, "delete")) {
        size_t to = input_after(data, len, cur);
        if (to > cur) input_edit(fv, data, len, cur, to, "", 0, cur);
        return V_TRUE;
    }
    // A printable key inserts itself. `space` is the one printable name that is
    // a word, because `tui.key()` names the character `" "` as `"space"`.
    if (input_is(name, "space")) {
        input_edit(fv, data, len, cur, cur, " ", 1, cur + 1);
        return V_TRUE;
    }
    if (name && name->len > 0) {
        uint32_t cp = 0;
        size_t used = tui_utf8((const unsigned char *)name->data, name->len, &cp);
        if (used == name->len && cp >= 0x20 && cp != 0x7f) {
            input_edit(fv, data, len, cur, cur, name->data, name->len, cur + name->len);
            return V_TRUE;
        }
    }
    return V_FALSE;
}

// The character a masked field draws in place of every character of its value,
// or 0 for a field that shows what was typed. A masked value is still the real
// text: the mask changes the cell, not the string.
static uint32_t input_mask_cp(Str *mask) {
    if (!mask || mask->len == 0) return 0;
    uint32_t cp = 0;
    if (tui_utf8((const unsigned char *)mask->data, mask->len, &cp) == 0) return 0;
    return cp;
}

// The display column of the character at byte offset `at`: the width of
// everything in front of it.
static int input_col(const unsigned char *s, size_t len, size_t at, uint32_t mask_cp) {
    int col = 0;
    size_t i = 0;
    while (i < at && i < len) {
        uint32_t cp = 0;
        size_t used = tui_utf8(s + i, len - i, &cp);
        if (used == 0) break;
        col += tandem_cp_width(mask_cp ? mask_cp : cp);
        i += used;
    }
    return col;
}

// `tui.inputDraw(field, x, y, width, fg?, bg?)` -- the field inside a box of
// `width` cells: the value in it, the placeholder while it is empty, and the
// terminal cursor on the caret's cell while the field has focus. The value
// scrolls instead of hiding the caret: `fitted` says how far it has moved.
static Value tui_input_draw(Value fv, int x, int y, int width, int fg, int bg) {
    if (!is_objmap(fv)) {
        tandem_panic("Type error: tui.inputDraw takes a field from tui.input", 0, 0);
    }
    if (width <= 0) return V_UNDEF;
    if (!tuist.cur) tui_alloc(tuist.cols, tuist.rows);

    Str *val = input_str(fv, "value");
    const unsigned char *data = (const unsigned char *)(val ? val->data : "");
    size_t len = val ? val->len : 0;
    bool focused = tandem_truthy(tandem_objmap_get(fv, "focused", 0, 0));
    uint32_t mask_cp = input_mask_cp(input_str(fv, "mask"));

    for (int i = 0; i < width; i++) tui_put(x + i, y, ' ', fg, bg, 0);

    if (len == 0) {
        Str *ph = input_str(fv, "placeholder");
        const unsigned char *p = (const unsigned char *)(ph ? ph->data : "");
        size_t n = ph ? ph->len : 0;
        int col = 0;
        size_t i = 0;
        while (i < n) {
            uint32_t cp = 0;
            size_t used = tui_utf8(p + i, n - i, &cp);
            if (used == 0) break;
            int w = tandem_cp_width(cp);
            if (col + w > width) break;
            tui_put(x + col, y, cp, fg, bg, TUI_DIM);
            if (w > 1) tui_put_continuation(x + col + 1, y, fg, bg, TUI_DIM);
            col += w;
            i += used;
        }
        tandem_objmap_set(fv, "fitted", from_double(0));
        if (focused) {
            if (x >= 0 && x < tuist.cols && y >= 0 && y < tuist.rows) {
                tuist.cursor_x = x;
                tuist.cursor_y = y;
            }
        }
        return V_UNDEF;
    }

    size_t cur = (size_t)input_num(fv, "cursor", (double)len);
    if (cur > len) cur = len;
    int caret = input_col(data, len, cur, mask_cp);

    // The window the value is drawn through: long enough to hold the caret.
    size_t start = 0;
    int start_col = 0;
    if (caret > width - 1) {
        int want = caret - (width - 1);
        int col = 0;
        size_t i = 0;
        while (i < len && col < want) {
            uint32_t cp = 0;
            size_t used = tui_utf8(data + i, len - i, &cp);
            if (used == 0) break;
            col += tandem_cp_width(mask_cp ? mask_cp : cp);
            i += used;
        }
        start = i;
        start_col = col;
    }

    int col = 0;
    size_t i = start;
    while (i < len) {
        uint32_t cp = 0;
        size_t used = tui_utf8(data + i, len - i, &cp);
        if (used == 0) break;
        int w = tandem_cp_width(mask_cp ? mask_cp : cp);
        if (col + w > width) break;
        tui_put(x + col, y, mask_cp ? mask_cp : cp, fg, bg, 0);
        if (w > 1) tui_put_continuation(x + col + 1, y, fg, bg, 0);
        col += w;
        i += used;
    }
    tandem_objmap_set(fv, "fitted", from_double((double)start));
    if (focused) {
        int cx = x + (caret - start_col);
        if (cx >= 0 && cx < tuist.cols && y >= 0 && y < tuist.rows) {
            tuist.cursor_x = cx;
            tuist.cursor_y = y;
        }
    }
    return V_UNDEF;
}

// `tui.inputSet(field, value)` -- replaces the value, with the caret after the
// last character, which is where setting a field by code leaves it.
static Value tui_input_set(Value fv, Value text) {
    if (!is_objmap(fv)) {
        tandem_panic("Type error: tui.inputSet takes a field from tui.input", 0, 0);
    }
    Str *s = tui_str(text, "tui.inputSet");
    tandem_objmap_set(fv, "value", tandem_str_new(s->data, s->len));
    tandem_objmap_set(fv, "cursor", from_double((double)s->len));
    tandem_objmap_set(fv, "fitted", from_double(0));
    return V_UNDEF;
}

// ---- the namespace -------------------------------------------------------

static void tui_start(void) {
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        // No tty: the framebuffer still works, and `present()` hands the bytes
        // back to the caller instead of writing them anywhere.
        if (!tuist.cur || !tuist.prev) tui_alloc(tuist.cols, tuist.rows);
        tuist.started = true;
        tuist.attached = false;
        return;
    }
    if (tcgetattr(STDIN_FILENO, &tuist.saved) == 0) {
        struct termios raw = tuist.saved;
        raw.c_iflag &= (tcflag_t) ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON);
        raw.c_oflag &= (tcflag_t) ~OPOST;
        raw.c_lflag &= (tcflag_t) ~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
        raw.c_cflag &= (tcflag_t) ~(CSIZE | PARENB);
        raw.c_cflag |= CS8;
        raw.c_cc[VMIN] = 0;
        raw.c_cc[VTIME] = 0;
        if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) == 0) tuist.saved_tty = true;
    }
    struct winsize ws;
    int cols = 80, rows = 24;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        cols = ws.ws_col;
        rows = ws.ws_row;
    }
    tui_alloc(cols, rows);
    // The alternate screen, cleared, with the cursor hidden: what the program
    // draws is a frame of its own and the shell's scrollback is untouched.
    static const char enter[] = "\x1b[?1049h\x1b[2J\x1b[H\x1b[?25l";
    ssize_t ignored = write(STDOUT_FILENO, enter, sizeof enter - 1);
    (void)ignored;
    tuist.attached = true;
    tuist.started = true;
    static bool registered = false;
    if (!registered) {
        atexit(tui_restore_at_exit);
        registered = true;
    }
}

// Put the terminal back and answer the bytes that did it, whether or not a
// terminal was there to receive them: a headless program gets the sequence
// itself, which is what makes the restore something a case can read rather than
// a promise the code makes about a screen nobody is looking at.
static Value tui_restore(void) {
    if (tuist.attached) tui_write_all(TUI_RESTORE, sizeof TUI_RESTORE - 1);
    tui_release_tty();
    return tandem_str_new(TUI_RESTORE, sizeof TUI_RESTORE - 1);
}

static void tui_stop(void) {
    tui_restore();
}

Value tandem_tui_method(uint32_t id, int argc, Value a0, Value a1, Value a2, Value a3,
                        Value a4, Value a5) {
    switch (id) {
        case M_TUI_START: {
            tui_start();
            return tuist.attached ? V_TRUE : V_FALSE;
        }
        case M_TUI_STOP:
            tui_stop();
            return V_UNDEF;
        case M_TUI_RESTORE:
            return tui_restore();
        case M_TUI_ATTACHED:
            return tuist.attached ? V_TRUE : V_FALSE;
        case M_TUI_SIZE: {
            Value a = tandem_array_new(2);
            tandem_array_push(a, from_double((double)tuist.cols));
            tandem_array_push(a, from_double((double)tuist.rows));
            return a;
        }
        case M_TUI_RESIZE: {
            tui_need(argc, 2, "tui.resize");
            int cols = tui_int(a0, "tui.resize");
            int rows = tui_int(a1, "tui.resize");
            if (cols < 1 || rows < 1 || cols > 1000 || rows > 500) {
                tandem_panic("Type error: tui.resize takes 1..1000 columns and 1..500 rows", 0, 0);
            }
            tui_alloc(cols, rows);
            return V_UNDEF;
        }
        case M_TUI_CLEAR:
            if (tuist.cur) {
                size_t n = (size_t)tuist.cols * (size_t)tuist.rows;
                for (size_t i = 0; i < n; i++) {
                    tuist.cur[i].cp = 0;
                    tuist.cur[i].fg = -1;
                    tuist.cur[i].bg = -1;
                    tuist.cur[i].attrs = 0;
                }
            }
            return V_UNDEF;
        case M_TUI_TEXT: {
            tui_need(argc, 3, "tui.text");
            int x = tui_int(a0, "tui.text");
            int y = tui_int(a1, "tui.text");
            Str *s = tui_str(a2, "tui.text");
            int fg = tui_colour(a3, "tui.text");
            int bg = tui_colour(a4, "tui.text");
            uint8_t attrs = tui_attrs(a5, "tui.text");
            if (!tuist.cur) tui_alloc(tuist.cols, tuist.rows);
            if (y < 0 || y >= tuist.rows || x >= tuist.cols) return V_UNDEF;
            const unsigned char *p = (const unsigned char *)s->data;
            size_t n = s->len;
            int cx = x;
            int last = -1; // the cell a zero-width code point would attach to
            while (n > 0) {
                if (cx >= tuist.cols) break;
                uint32_t cp = 0;
                size_t used = tui_utf8(p, n, &cp);
                int w = tandem_cp_width(cp);
                if (w == 0) {
                    if (last >= 0) tui_put_mark(last, y, cp);
                } else if (w > 1 && cx + 1 >= tuist.cols) {
                    // One column left is not enough for the glyph: the cell is
                    // blank instead. Drawing the leader alone would hand the
                    // terminal a wide character with no second column for it to
                    // cover, and the terminal then decides for itself how the row
                    // ends -- a wrap, a clipped half, or a column of the row
                    // after it. A blank is the only honest answer at that edge.
                    tui_put(cx, y, ' ', fg, bg, attrs);
                    last = cx;
                    cx += w;
                } else {
                    tui_put(cx, y, cp, fg, bg, attrs);
                    if (w > 1) tui_put_continuation(cx + 1, y, fg, bg, attrs);
                    last = cx;
                    cx += w;
                }
                p += used;
                n -= used;
            }
            return V_UNDEF;
        }
        case M_TUI_BOX: {
            tui_need(argc, 4, "tui.box");
            int x = tui_int(a0, "tui.box");
            int y = tui_int(a1, "tui.box");
            int w = tui_int(a2, "tui.box");
            int h = tui_int(a3, "tui.box");
            int fg = tui_colour(a4, "tui.box");
            int bg = tui_colour(a5, "tui.box");
            if (!tuist.cur) tui_alloc(tuist.cols, tuist.rows);
            if (w <= 0 || h <= 0) return V_UNDEF;
            if (y + h <= 0 || y >= tuist.rows || x + w <= 0 || x >= tuist.cols) return V_UNDEF;
            const int from_x = x < 0 ? 0 : x;
            const int to_x = x + w > tuist.cols ? tuist.cols : x + w;
            const int from_y = y < 0 ? 0 : y;
            const int to_y = y + h > tuist.rows ? tuist.rows : y + h;
            for (int i = from_x; i < to_x; i++) {
                if (y >= 0 && y < tuist.rows) tui_put(i, y, 0x2500, fg, bg, 0);          // ─
                if (y + h - 1 >= 0 && y + h - 1 < tuist.rows) tui_put(i, y + h - 1, 0x2500, fg, bg, 0);  // ─
            }
            for (int j = from_y; j < to_y; j++) {
                tui_put(x, j, 0x2502, fg, bg, 0);              // │
                tui_put(x + w - 1, j, 0x2502, fg, bg, 0);      // │
            }
            tui_put(x, y, 0x250c, fg, bg, 0);                              // ┌
            tui_put(x + w - 1, y, 0x2510, fg, bg, 0);                      // ┐
            tui_put(x, y + h - 1, 0x2514, fg, bg, 0);                      // └
            tui_put(x + w - 1, y + h - 1, 0x2518, fg, bg, 0);              // ┘
            return V_UNDEF;
        }
        case M_TUI_CURSOR: {
            tui_need(argc, 2, "tui.cursor");
            int x = tui_int(a0, "tui.cursor");
            int y = tui_int(a1, "tui.cursor");
            tuist.cursor_x = x;
            tuist.cursor_y = y;
            return V_UNDEF;
        }
        case M_TUI_PRESENT:
            if (!tuist.cur) tui_alloc(tuist.cols, tuist.rows);
            return tui_present();
        case M_TUI_INPUT:
            return tui_input_new(argc >= 1 ? a0 : V_UNDEF);
        case M_TUI_INPUT_KEY:
            tui_need(argc, 2, "tui.inputKey");
            return tui_input_key(a0, a1);
        case M_TUI_INPUT_DRAW: {
            tui_need(argc, 4, "tui.inputDraw");
            int x = tui_int(a1, "tui.inputDraw");
            int y = tui_int(a2, "tui.inputDraw");
            int width = tui_int(a3, "tui.inputDraw");
            int fg = tui_colour(a4, "tui.inputDraw");
            int bg = tui_colour(a5, "tui.inputDraw");
            return tui_input_draw(a0, x, y, width, fg, bg);
        }
        case M_TUI_INPUT_SET: {
            tui_need(argc, 2, "tui.inputSet");
            return tui_input_set(a0, a1);
        }
        case M_TUI_FEED: {
            tui_need(argc, 1, "tui.feed");
            Str *s = tui_str(a0, "tui.feed");
            tui_push(s->data, s->len);
            return V_UNDEF;
        }
        case M_TUI_KEY: {
            int timeout = -1;
            if (argc >= 1 && a0 != V_UNDEF) timeout = tui_int(a0, "tui.key");
            return tui_next_key(timeout);
        }
        case M_TUI_MOUSE: {
            tui_need(argc, 1, "tui.mouse");
            bool on = tandem_truthy(a0);
            tuist.mouse_on = on;
            if (tuist.attached) {
                // 1000 is "report presses and releases", 1002 adds the motion
                // a drag needs, and 1006 is the SGR form: one report per event,
                // with the cell the pointer is on, instead of the old
                // coordinate encoding that ran out at column 223.
                const char *seq = on ? "\x1b[?1000h\x1b[?1002h\x1b[?1006h"
                                     : "\x1b[?1000l\x1b[?1002l\x1b[?1006l";
                size_t len = strlen(seq);
                size_t off = 0;
                while (off < len) {
                    ssize_t w = write(STDOUT_FILENO, seq + off, len - off);
                    if (w < 0) {
                        if (errno == EINTR) continue;
                        break;
                    }
                    off += (size_t)w;
                }
            }
            return on && tuist.attached ? V_TRUE : V_FALSE;
        }
        default:
            return V_UNDEF;
    }
}
