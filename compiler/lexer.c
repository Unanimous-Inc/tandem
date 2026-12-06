// Tokenizer: source text in, flat token array out. No regular expressions in
// the hot path; classification is by character code.

#include "ast.h"

static const char *const KEYWORDS[] = {
    "let", "const", "fn", "return", "if", "else", "while", "do", "for", "of",
    "break", "continue", "true", "false", "null", "undefined", "async", "await",
    "yield", "typeof", "class", "new", "this", "super", "instanceof", "import",
    "export", NULL,
};

// Longest first, so "===" wins over "==" and "=>" over "=".
static const char *const OPERATORS[] = {
    "===", "!==", "==", "!=", "<=", ">=", "&&", "||", "=>", "++", "--", "...",
    "+=", "-=", "*=", "/=", "%=", "+", "-", "*", "/", "%", "=", "<", ">", "!",
    "|", NULL,
};

static const char PUNCTUATION[] = "(){}[];,.:?";

static bool is_digit(int c) { return c >= '0' && c <= '9'; }
static bool is_ident_start(int c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
static bool is_ident_part(int c) { return is_ident_start(c) || is_digit(c); }
static bool is_space(int c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' ||
           c == '\f';
}

static bool is_keyword(const char *s, size_t len) {
    for (int i = 0; KEYWORDS[i]; i++) {
        if (strlen(KEYWORDS[i]) == len && memcmp(KEYWORDS[i], s, len) == 0)
            return true;
    }
    return false;
}

typedef struct {
    const char *src;
    size_t len;
    size_t pos;
    int line;
    int col;
} Lexer;

static void advance(Lexer *lx, int count) {
    for (int k = 0; k < count && lx->pos < lx->len; k++) {
        if (lx->src[lx->pos] == '\n') {
            lx->line++;
            lx->col = 1;
        } else {
            lx->col++;
        }
        lx->pos++;
    }
}

static int peek(const Lexer *lx, size_t offset) {
    size_t at = lx->pos + offset;
    return at < lx->len ? (unsigned char)lx->src[at] : 0;
}

static void push(TokenVec *out, TokType type, char *text, size_t len, double num,
                 int line, int col) {
    Token t;
    t.type = type;
    t.num = num;
    t.text = text;
    t.len = len;
    t.line = line;
    t.col = col;
    vec_push(*out, t);
}

void lex(const char *source, const char *file, TokenVec *out) {
    Lexer lx = {source, strlen(source), 0, 1, 1};
    g_err_file = file;

    for (;;) {
        // whitespace and comments
        for (;;) {
            while (lx.pos < lx.len && is_space((unsigned char)lx.src[lx.pos]))
                advance(&lx, 1);
            if (peek(&lx, 0) == '/' && peek(&lx, 1) == '/') {
                while (lx.pos < lx.len && lx.src[lx.pos] != '\n') advance(&lx, 1);
                continue;
            }
            if (peek(&lx, 0) == '/' && peek(&lx, 1) == '*') {
                int start_line = lx.line, start_col = lx.col;
                advance(&lx, 2);
                for (;;) {
                    if (lx.pos >= lx.len)
                        compile_error(start_line, start_col,
                                      "Unterminated block comment");
                    if (peek(&lx, 0) == '*' && peek(&lx, 1) == '/') {
                        advance(&lx, 2);
                        break;
                    }
                    advance(&lx, 1);
                }
                continue;
            }
            break;
        }

        if (lx.pos >= lx.len) break;
        int start_line = lx.line, start_col = lx.col;
        int c = (unsigned char)lx.src[lx.pos];

        if (is_digit(c)) {
            size_t start = lx.pos;
            while (lx.pos < lx.len && is_digit((unsigned char)lx.src[lx.pos]))
                advance(&lx, 1);
            if (peek(&lx, 0) == '.' && is_digit(peek(&lx, 1))) {
                advance(&lx, 1);
                while (lx.pos < lx.len && is_digit((unsigned char)lx.src[lx.pos]))
                    advance(&lx, 1);
            }
            char *text = arena_strndup(lx.src + start, lx.pos - start);
            push(out, TOK_NUM, text, lx.pos - start, strtod(text, NULL),
                 start_line, start_col);
            continue;
        }

        if (c == '"' || c == '\'') {
            int quote = c;
            advance(&lx, 1);
            Buf b;
            buf_init(&b);
            for (;;) {
                if (lx.pos >= lx.len) {
                    free(b.data);
                    compile_error(start_line, start_col, "Unterminated string");
                }
                int ch = (unsigned char)lx.src[lx.pos];
                if (ch == quote) {
                    advance(&lx, 1);
                    break;
                }
                if (ch == '\\') {
                    advance(&lx, 1);
                    if (lx.pos >= lx.len) {
                        free(b.data);
                        compile_error(start_line, start_col, "Unterminated string");
                    }
                    char esc = lx.src[lx.pos];
                    advance(&lx, 1);
                    switch (esc) {
                        case 'n': buf_char(&b, '\n'); break;
                        case 't': buf_char(&b, '\t'); break;
                        case 'r': buf_char(&b, '\r'); break;
                        case '0': buf_char(&b, '\0'); break;
                        case 'e': buf_char(&b, '\x1b'); break;
                        default: buf_char(&b, esc); break;
                    }
                    continue;
                }
                buf_char(&b, (char)ch);
                advance(&lx, 1);
            }
            char *text = arena_strndup(b.data ? b.data : "", b.len);
            push(out, TOK_STR, text, b.len, 0, start_line, start_col);
            free(b.data);
            continue;
        }

        if (is_ident_start(c)) {
            size_t start = lx.pos;
            while (lx.pos < lx.len && is_ident_part((unsigned char)lx.src[lx.pos]))
                advance(&lx, 1);
            size_t len = lx.pos - start;
            char *text = arena_strndup(lx.src + start, len);
            push(out, is_keyword(text, len) ? TOK_KW : TOK_NAME, text, len, 0,
                 start_line, start_col);
            continue;
        }

        // Operators first: "..." starts with '.', which is also punctuation.
        bool matched = false;
        for (int i = 0; OPERATORS[i]; i++) {
            size_t oplen = strlen(OPERATORS[i]);
            if (lx.pos + oplen <= lx.len &&
                memcmp(lx.src + lx.pos, OPERATORS[i], oplen) == 0) {
                char *text = arena_strdup(OPERATORS[i]);
                advance(&lx, (int)oplen);
                push(out, TOK_OP, text, oplen, 0, start_line, start_col);
                matched = true;
                break;
            }
        }
        if (matched) continue;

        if (c && strchr(PUNCTUATION, c) && c != 0) {
            char *text = arena_strndup(lx.src + lx.pos, 1);
            advance(&lx, 1);
            push(out, TOK_PUNC, text, 1, 0, start_line, start_col);
            continue;
        }

        if (c >= 32 && c < 127)
            compile_error(start_line, start_col, "Unexpected character '%c'", c);
        compile_error(start_line, start_col, "Unexpected character 0x%02X", c);
    }

    push(out, TOK_EOF, (char *)"", 0, 0, lx.line, lx.col);
}
