// Tandem compiler: shared definitions.
//
// Memory comes from an arena and is never freed: a compile is one short-lived
// process, and a failed compile exits after printing its error. Errors unwind
// with longjmp (see ERR_TRY), so the front end can be written like the
// recursive-descent code it is.

#ifndef TANDEMC_H
#define TANDEMC_H

#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

// ---- memory -------------------------------------------------------------

void *arena_alloc(size_t size);
void *arena_realloc(void *p, size_t old_size, size_t new_size);
char *arena_strdup(const char *s);
char *arena_strndup(const char *s, size_t n);
char *str_fmt(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// ---- growable arrays ----------------------------------------------------

#define VEC_DECL(Name, T)                                                     \
    typedef struct {                                                          \
        T *data;                                                              \
        int len;                                                              \
        int cap;                                                              \
    } Name

#define vec_push(v, x)                                                        \
    do {                                                                      \
        if ((v).len == (v).cap) {                                             \
            int old_cap = (v).cap;                                            \
            (v).cap = old_cap ? old_cap * 2 : 8;                              \
            (v).data = arena_realloc((v).data,                                \
                                     (size_t)old_cap * sizeof(*(v).data),     \
                                     (size_t)(v).cap * sizeof(*(v).data));    \
        }                                                                     \
        (v).data[(v).len++] = (x);                                            \
    } while (0)

// ---- text buffers --------------------------------------------------------

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} Buf;

void buf_init(Buf *b);
void buf_add(Buf *b, const char *s, size_t n);
void buf_str(Buf *b, const char *s);
void buf_char(Buf *b, char c);
void buf_printf(Buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void buf_vprintf(Buf *b, const char *fmt, va_list ap);

void tandem_format_number(double d, char *buf, size_t cap);

// ---- int-keyed map (sym id -> value) -------------------------------------

typedef struct {
    int *keys;
    void **vals;
    int cap;
    int len;
} IntMap;

void *imap_get(const IntMap *m, int key);
void imap_put(IntMap *m, int key, void *val);

// ---- string-keyed map (text -> int) --------------------------------------

typedef struct {
    char **keys;
    int *vals;
    int cap;
    int len;
} StrMap;

void strmap_init(StrMap *m);
int strmap_get(const StrMap *m, const char *key); // -1 when absent
void strmap_put(StrMap *m, const char *key, int val);

// ---- errors --------------------------------------------------------------

typedef struct ErrFrame {
    jmp_buf env;
    struct ErrFrame *prev;
} ErrFrame;

extern ErrFrame *g_err_frame;
extern char g_err_msg[2048];
extern int g_err_line;
extern int g_err_col;
extern const char *g_err_file;

// Begin a protected region. Evaluates true when an error unwound into it.
// setjmp has to be called in the function that wants to catch, hence the
// macro rather than a helper function.
#define ERR_TRY(frame)                                                        \
    ((frame).prev = g_err_frame, g_err_frame = &(frame),                      \
     setjmp((frame).env) != 0)
#define ERR_END(frame) (g_err_frame = (frame).prev)

// The front end is recursive, so a pathologically nested input would
// otherwise run out of C stack. Real code nests far less than this.
#ifndef TANDEM_MAX_DEPTH
// Overridable at build time (-DTANDEM_MAX_DEPTH=...). One level of nesting
// costs two or more units. The default is far beyond real code: 30,000 levels
// of parenthesised expressions (60,000 units) were verified to compile and run
// on an ordinary 8 MiB C stack, so 32768 stays well inside it.
#define TANDEM_MAX_DEPTH 32768
#endif

extern int g_depth;
extern int g_parse_errors; // syntax errors recovered from; compilation stops after 1

#define DEPTH_GUARD(line, col)                                                  \
    do {                                                                        \
        if (++g_depth > TANDEM_MAX_DEPTH)                                       \
            compile_error(line, col, "Nesting is too deep (the limit is %d levels)", \
                          TANDEM_MAX_DEPTH);                                    \
    } while (0)
#define DEPTH_LEAVE() (--g_depth)

// Report a compile error at a source position and unwind. `g_err_file` names
// the file the position belongs to; every phase keeps it current.
void compile_error(int line, int col, const char *fmt, ...)
    __attribute__((noreturn, format(printf, 3, 4)));
// An internal failure (a bug in the compiler or an unreadable file).
void fatal_error(const char *fmt, ...) __attribute__((noreturn, format(printf, 1, 2)));

#endif
