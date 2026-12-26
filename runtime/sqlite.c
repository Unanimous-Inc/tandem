// An embedded database: the system SQLite, behind handle numbers.
//
// A database and a statement are plain numbers, the way a socket is a
// descriptor, so a program can put them in a variable, pass them to a
// function and compare them without a wrapper type. The surface is small on
// purpose: open, exec for the DDL and the one-shot statements, changes for the
// rows the last write touched, prepare/step/bind/finalize for anything that
// runs more than once or reads rows back, and a typed column read whose answer
// is a Tandem value (number, string, null).
//
// The build links the system libsqlite3 when the machine has it. When it does
// not, this file still compiles and every call answers the same Error saying
// the build has no database, so a program that cannot run says so at the call
// instead of failing to link.

#define _GNU_SOURCE
#include "tandem.h"

#include <stdlib.h>
#include <string.h>

#ifdef TANDEM_NO_SQLITE

Value tandem_sqlite_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    (void)id; (void)argc; (void)a0; (void)a1; (void)a2;
    tandem_throw(tandem_error_new(
        "sqlite: this Tandem build has no SQLite support (libsqlite3 was not "
        "found at build time)"));
    return V_UNDEF;
}

bool tandem_sqlite_available(void) { return false; }
const char *tandem_sqlite_version(void) { return ""; }

#else

#include <sqlite3.h>

#define SQLITE_MAX_DB 32
#define SQLITE_MAX_STMT 256

typedef struct {
    sqlite3 *db;
    bool open;
    // The extended result code of the most recent refusal on this database.
    // `0` means nothing has been refused, and a successful call does not
    // clear it: this is sqlite3_errcode's own rule, so a program that asks
    // after a call that worked reads the error it is about to handle.
    int last_code;
} SqlDb;

typedef struct {
    sqlite3_stmt *stmt;
    int db;
    bool open;
    bool done; // the last step reached SQLITE_DONE, so a bind starts a new pass
} SqlStmt;

static SqlDb g_dbs[SQLITE_MAX_DB];
static SqlStmt g_stmts[SQLITE_MAX_STMT];

bool tandem_sqlite_available(void) { return true; }
const char *tandem_sqlite_version(void) { return sqlite3_libversion(); }

static sqlite3 *db_of(Value v, const char *what) {
    double d = tandem_to_number(v, what, 0, 0);
    int handle = (int)d;
    if (d != (double)handle || handle < 1 || handle > SQLITE_MAX_DB ||
        !g_dbs[handle - 1].open) {
        char msg[128];
        snprintf(msg, sizeof msg, "sqlite: %s: no open database handle %g", what, d);
        tandem_throw(tandem_error_new(msg));
        return NULL;
    }
    return g_dbs[handle - 1].db;
}

static sqlite3_stmt *stmt_of(Value v, const char *what) {
    double d = tandem_to_number(v, what, 0, 0);
    int handle = (int)d;
    if (d != (double)handle || handle < 1 || handle > SQLITE_MAX_STMT ||
        !g_stmts[handle - 1].open) {
        char msg[128];
        snprintf(msg, sizeof msg, "sqlite: %s: no open statement handle %g", what, d);
        tandem_throw(tandem_error_new(msg));
        return NULL;
    }
    return g_stmts[handle - 1].stmt;
}

// ---- keyword case --------------------------------------------------------

// Tandem SQL writes its keywords in upper case: a lower-case spelling is
// refused before the engine sees the text, naming the word to write instead.
// The list is SQLite's keyword table plus the words PostgreSQL reserves and
// the type names the two share; its twin is in lib/sql/sql.tdm, the gate the
// PostgreSQL driver uses, and the two stay in step. A string literal, a quoted
// identifier and a comment are skipped, so their contents are free.
static const char *const SQL_KEYWORDS[] = {
    "ABORT", "ACTION", "ADD", "AFTER", "ALL", "ALTER", "ALWAYS", "ANALYSE",
    "ANALYZE", "AND", "ANY", "ARRAY", "AS", "ASC", "ASYMMETRIC", "ATTACH",
    "AUTHORIZATION", "AUTOINCREMENT", "BEFORE", "BEGIN", "BETWEEN", "BIGINT",
    "BIGSERIAL", "BINARY", "BLOB", "BOOL", "BOOLEAN", "BOTH", "BY", "BYTEA",
    "CASCADE", "CASE", "CAST", "CHAR", "CHECK", "COLLATE", "COLLATION",
    "COLUMN", "COMMIT", "COMMITTED", "CONCURRENTLY", "CONFLICT", "CONSTRAINT",
    "CREATE", "CROSS", "CURRENT", "CURRENT_CATALOG", "CURRENT_DATE",
    "CURRENT_ROLE", "CURRENT_SCHEMA", "CURRENT_TIME", "CURRENT_TIMESTAMP",
    "CURRENT_USER", "DATABASE", "DATE", "DECIMAL", "DEFAULT", "DEFERRABLE",
    "DEFERRED", "DELETE", "DESC", "DETACH", "DISTINCT", "DO", "DOUBLE",
    "DROP", "EACH", "ELSE", "END", "ESCAPE", "EXCEPT", "EXCLUDE", "EXCLUSIVE",
    "EXISTS", "EXPLAIN", "FAIL", "FALSE", "FETCH", "FILTER", "FIRST", "FLOAT",
    "FOLLOWING", "FOR", "FOREIGN", "FREEZE", "FROM", "FULL", "GENERATED",
    "GLOB", "GRANT", "GROUP", "GROUPS", "HAVING", "IF", "IGNORE", "ILIKE",
    "IMMEDIATE", "IN", "INDEX", "INDEXED", "INITIALLY", "INNER", "INSERT",
    "INSTEAD", "INT", "INTEGER", "INTERSECT", "INTO", "IS", "ISNULL",
    "ISOLATION", "JOIN", "JSON", "JSONB", "KEY", "LAST", "LATERAL", "LEADING",
    "LEFT", "LEVEL", "LIKE", "LIMIT", "LOCALTIME", "LOCALTIMESTAMP", "MATCH",
    "MATERIALIZED", "NATURAL", "NO", "NOT", "NOTHING", "NOTNULL", "NULL",
    "NULLS", "NUMERIC", "OF", "OFFSET", "ON", "ONLY", "OR", "ORDER", "OTHERS",
    "OUTER", "OVER", "PARTITION", "PLACING", "PLAN", "PRAGMA", "PRECEDING",
    "PRECISION", "PRIMARY", "QUERY", "RAISE", "RANGE", "READ", "REAL",
    "RECURSIVE", "REFERENCES", "REGEXP", "REINDEX", "RELEASE", "RENAME",
    "REPEATABLE", "REPLACE", "RESTRICT", "RETURNING", "REVOKE", "RIGHT",
    "ROLLBACK", "ROW", "ROWS", "SAVEPOINT", "SELECT", "SERIAL",
    "SERIALIZABLE", "SESSION_USER", "SET", "SHOW", "SIMILAR", "SMALLINT",
    "SOME", "SYMMETRIC", "SYSTEM_USER", "TABLE", "TABLESAMPLE", "TEMP",
    "TEMPORARY", "TEXT", "THEN", "TIES", "TIME", "TIMESTAMP", "TIMESTAMPTZ",
    "TO", "TRAILING", "TRANSACTION", "TRIGGER", "TRUE", "TRUNCATE",
    "UNBOUNDED", "UNCOMMITTED", "UNION", "UNIQUE", "UPDATE", "USER", "USING",
    "UUID", "VACUUM", "VALUES", "VARCHAR", "VARIADIC", "VERBOSE", "VIEW",
    "VIRTUAL", "WHEN", "WHERE", "WINDOW", "WITH", "WITHIN", "WITHOUT",
    NULL,
};

static bool sql_word_start(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

static bool sql_word_part(unsigned char c) {
    return sql_word_start(c) || (c >= '0' && c <= '9') || c == '$';
}

// The first lower-case or mixed-case keyword in `sql`, as the upper-case
// spelling to write, with the text that was written and its length. NULL when
// every keyword already is upper case.
static const char *sql_lower_keyword(const char *sql, size_t len,
                                     const char **written, size_t *wlen) {
    size_t i = 0;
    while (i < len) {
        char c = sql[i];
        if (c == '\'' || c == '"' || c == '`') {
            char q = c;
            i++;
            while (i < len) {
                if (sql[i] == q) {
                    if (i + 1 < len && sql[i + 1] == q) { i += 2; continue; }
                    i++;
                    break;
                }
                i++;
            }
            continue;
        }
        if (c == '[') {
            i++;
            while (i < len && sql[i] != ']') i++;
            if (i < len) i++;
            continue;
        }
        if (c == '-' && i + 1 < len && sql[i + 1] == '-') {
            i += 2;
            while (i < len && sql[i] != '\n') i++;
            continue;
        }
        if (c == '/' && i + 1 < len && sql[i + 1] == '*') {
            int depth = 1;
            i += 2;
            while (i < len && depth > 0) {
                if (sql[i] == '/' && i + 1 < len && sql[i + 1] == '*') {
                    depth++;
                    i += 2;
                } else if (sql[i] == '*' && i + 1 < len && sql[i + 1] == '/') {
                    depth--;
                    i += 2;
                } else {
                    i++;
                }
            }
            continue;
        }
        if (c == '$') {
            if (i + 1 < len && sql[i + 1] >= '0' && sql[i + 1] <= '9') {
                i += 2;
                while (i < len && sql[i] >= '0' && sql[i] <= '9') i++;
                continue;
            }
            size_t j = i + 1;
            while (j < len && sql[j] != '$' &&
                   sql_word_part((unsigned char)sql[j]))
                j++;
            if (j < len && sql[j] == '$') {
                size_t taglen = j - i + 1;
                size_t k = j + 1;
                bool closed = false;
                while (k + taglen <= len) {
                    if (memcmp(sql + k, sql + i, taglen) == 0) {
                        i = k + taglen;
                        closed = true;
                        break;
                    }
                    k++;
                }
                if (closed) continue;
            }
            i++;
            continue;
        }
        if (sql_word_start((unsigned char)c)) {
            size_t start = i;
            i++;
            while (i < len && sql_word_part((unsigned char)sql[i])) i++;
            size_t n = i - start;
            for (int k = 0; SQL_KEYWORDS[k]; k++) {
                const char *kw = SQL_KEYWORDS[k];
                if (strlen(kw) != n) continue;
                bool same = true, upper = true;
                for (size_t m = 0; m < n; m++) {
                    unsigned char got = (unsigned char)sql[start + m];
                    if (got >= 'a' && got <= 'z') {
                        upper = false;
                        got = (unsigned char)(got - 'a' + 'A');
                    }
                    if (got != (unsigned char)kw[m]) {
                        same = false;
                        break;
                    }
                }
                if (same && !upper) {
                    *written = sql + start;
                    *wlen = n;
                    return kw;
                }
                if (same) break;
            }
            continue;
        }
        i++;
    }
    return NULL;
}

// Answers true when the text was refused, and the caller returns at once: a
// throw only flags the exception, so the statement must not run after it.
static bool refuse_sql_keyword_case(const char *door, const char *sql) {
    const char *written = NULL;
    size_t wlen = 0;
    const char *upper = sql_lower_keyword(sql, strlen(sql), &written, &wlen);
    if (!upper) return false;
    char word[48];
    size_t n = wlen < sizeof word - 1 ? wlen : sizeof word - 1;
    memcpy(word, written, n);
    word[n] = '\0';
    char msg[200];
    snprintf(msg, sizeof msg,
             "%s: SQL keywords are upper case: write '%s' as '%s'",
             door, word, upper);
    tandem_throw(tandem_error_new(msg));
    return true;
}

// ---- options ------------------------------------------------------------

static bool opt_has(Value opts, const char *key) {
    return is_objmap(opts) && tandem_objmap_has(opts, key);
}

static bool opt_bool(Value opts, const char *key, bool def) {
    if (!opt_has(opts, key)) return def;
    return tandem_truthy(tandem_objmap_get(opts, key, 0, 0));
}

// ---- result codes -------------------------------------------------------

// The primary name of a result code, then the extended names this table knows.
// An extended code that is not here still answers its primary name, and
// `sqlite.errorCode` carries the exact number, so nothing is lost: the two
// doors are the symbol and the number, not a guess at either.
static const char *primary_name(int code) {
    switch (code & 0xFF) {
        case SQLITE_OK: return "SQLITE_OK";
        case SQLITE_ERROR: return "SQLITE_ERROR";
        case SQLITE_INTERNAL: return "SQLITE_INTERNAL";
        case SQLITE_PERM: return "SQLITE_PERM";
        case SQLITE_ABORT: return "SQLITE_ABORT";
        case SQLITE_BUSY: return "SQLITE_BUSY";
        case SQLITE_LOCKED: return "SQLITE_LOCKED";
        case SQLITE_NOMEM: return "SQLITE_NOMEM";
        case SQLITE_READONLY: return "SQLITE_READONLY";
        case SQLITE_INTERRUPT: return "SQLITE_INTERRUPT";
        case SQLITE_IOERR: return "SQLITE_IOERR";
        case SQLITE_CORRUPT: return "SQLITE_CORRUPT";
        case SQLITE_NOTFOUND: return "SQLITE_NOTFOUND";
        case SQLITE_FULL: return "SQLITE_FULL";
        case SQLITE_CANTOPEN: return "SQLITE_CANTOPEN";
        case SQLITE_PROTOCOL: return "SQLITE_PROTOCOL";
        case SQLITE_EMPTY: return "SQLITE_EMPTY";
        case SQLITE_SCHEMA: return "SQLITE_SCHEMA";
        case SQLITE_TOOBIG: return "SQLITE_TOOBIG";
        case SQLITE_CONSTRAINT: return "SQLITE_CONSTRAINT";
        case SQLITE_MISMATCH: return "SQLITE_MISMATCH";
        case SQLITE_MISUSE: return "SQLITE_MISUSE";
        case SQLITE_NOLFS: return "SQLITE_NOLFS";
        case SQLITE_AUTH: return "SQLITE_AUTH";
        case SQLITE_FORMAT: return "SQLITE_FORMAT";
        case SQLITE_RANGE: return "SQLITE_RANGE";
        case SQLITE_NOTADB: return "SQLITE_NOTADB";
        case SQLITE_NOTICE: return "SQLITE_NOTICE";
        case SQLITE_WARNING: return "SQLITE_WARNING";
        case SQLITE_ROW: return "SQLITE_ROW";
        case SQLITE_DONE: return "SQLITE_DONE";
        default: return "SQLITE_UNKNOWN";
    }
}

static const char *extended_name(int code) {
    switch (code) {
        case SQLITE_CONSTRAINT_CHECK: return "SQLITE_CONSTRAINT_CHECK";
        case SQLITE_CONSTRAINT_FOREIGNKEY: return "SQLITE_CONSTRAINT_FOREIGNKEY";
        case SQLITE_CONSTRAINT_NOTNULL: return "SQLITE_CONSTRAINT_NOTNULL";
        case SQLITE_CONSTRAINT_PRIMARYKEY: return "SQLITE_CONSTRAINT_PRIMARYKEY";
        case SQLITE_CONSTRAINT_TRIGGER: return "SQLITE_CONSTRAINT_TRIGGER";
        case SQLITE_CONSTRAINT_UNIQUE: return "SQLITE_CONSTRAINT_UNIQUE";
        case SQLITE_CONSTRAINT_VTAB: return "SQLITE_CONSTRAINT_VTAB";
        case SQLITE_CONSTRAINT_ROWID: return "SQLITE_CONSTRAINT_ROWID";
        case SQLITE_BUSY_RECOVERY: return "SQLITE_BUSY_RECOVERY";
        case SQLITE_BUSY_SNAPSHOT: return "SQLITE_BUSY_SNAPSHOT";
        case SQLITE_LOCKED_SHAREDCACHE: return "SQLITE_LOCKED_SHAREDCACHE";
        case SQLITE_READONLY_RECOVERY: return "SQLITE_READONLY_RECOVERY";
        case SQLITE_READONLY_CANTLOCK: return "SQLITE_READONLY_CANTLOCK";
        case SQLITE_READONLY_ROLLBACK: return "SQLITE_READONLY_ROLLBACK";
        case SQLITE_READONLY_DBMOVED: return "SQLITE_READONLY_DBMOVED";
        case SQLITE_READONLY_DIRECTORY: return "SQLITE_READONLY_DIRECTORY";
        case SQLITE_IOERR_READ: return "SQLITE_IOERR_READ";
        case SQLITE_IOERR_WRITE: return "SQLITE_IOERR_WRITE";
        case SQLITE_IOERR_FSYNC: return "SQLITE_IOERR_FSYNC";
        case SQLITE_IOERR_NOMEM: return "SQLITE_IOERR_NOMEM";
        case SQLITE_IOERR_SHORT_READ: return "SQLITE_IOERR_SHORT_READ";
        case SQLITE_ABORT_ROLLBACK: return "SQLITE_ABORT_ROLLBACK";
        case SQLITE_CANTOPEN_NOTEMPDIR: return "SQLITE_CANTOPEN_NOTEMPDIR";
        default: return primary_name(code);
    }
}

// Every refusal on a database is recorded, so the driver can raise a SqlError
// carrying sqlite's own code after catching the message this module threw.
static void note_failure(int handle, int rc) {
    if (handle >= 1 && handle <= SQLITE_MAX_DB && g_dbs[handle - 1].open)
        g_dbs[handle - 1].last_code = rc;
}

// The column name a type code answers, so a caller can branch on the type
// instead of guessing from the value.
static const char *column_type_name(int type) {
    switch (type) {
        case SQLITE_INTEGER: return "integer";
        case SQLITE_FLOAT: return "float";
        case SQLITE_TEXT: return "text";
        case SQLITE_BLOB: return "blob";
        default: return "null";
    }
}

// One open for both doors: sqlite.open is openWith's default mask, so the two
// cannot disagree about the busy timeout or about what a full handle table
// answers.
static Value sqlite_open_handle(const char *path, int flags, const char *who) {
    sqlite3 *db = NULL;
    int rc = sqlite3_open_v2(path, &db, flags, NULL);
    if (rc != SQLITE_OK) {
        char msg[400];
        snprintf(msg, sizeof msg, "%s '%s': %s", who, path,
                 db ? sqlite3_errmsg(db) : sqlite3_errstr(rc));
        if (db) sqlite3_close(db);
        tandem_throw(tandem_error_new(msg));
        return V_UNDEF;
    }
    // A statement that waits for a lock is usually the right default in an
    // embedded database: the alternative is an instant SQLITE_BUSY.
    sqlite3_busy_timeout(db, 5000);
    for (int i = 0; i < SQLITE_MAX_DB; i++) {
        if (g_dbs[i].open) continue;
        g_dbs[i].db = db;
        g_dbs[i].open = true;
        g_dbs[i].last_code = 0;
        return from_double((double)(i + 1));
    }
    sqlite3_close(db);
    tandem_throw(tandem_error_new("sqlite: too many open databases"));
    return V_UNDEF;
}

Value tandem_sqlite_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    switch (id) {
        case M_SQLITE_OPEN: {
            if (argc < 1 || !is_str(a0)) {
                tandem_throw(tandem_error_new("sqlite.open expects a file path or \":memory:\""));
                return V_UNDEF;
            }
            const char *path = str_view(a0)->data;
            return sqlite_open_handle(path, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
                                      "sqlite.open");
        }
        case M_SQLITE_OPEN_WITH: {
            // The same open, with the caller choosing the flags. The reference
            // spells these as an options object (`{ readOnly: true }`); so does
            // this, and a bare number is taken as the sqlite3_open_v2 mask for
            // a caller that knows it.
            if (argc < 1 || !is_str(a0)) {
                tandem_throw(tandem_error_new("sqlite.openWith expects a file path"));
                return V_UNDEF;
            }
            const char *path = str_view(a0)->data;
            Value opts = argc > 1 ? a1 : V_UNDEF;
            int flags = 0;
            if (is_num(opts)) {
                flags = (int)to_double(opts);
            } else {
                bool readOnly = opt_bool(opts, "readOnly", false);
                bool readWrite = opt_bool(opts, "readWrite", !readOnly);
                bool create = opt_bool(opts, "create", !readOnly);
                if (readOnly) flags |= SQLITE_OPEN_READONLY;
                if (readWrite) flags |= SQLITE_OPEN_READWRITE;
                if (create) flags |= SQLITE_OPEN_CREATE;
                if (opt_bool(opts, "uri", false)) flags |= SQLITE_OPEN_URI;
                if (opt_bool(opts, "memory", false)) flags |= SQLITE_OPEN_MEMORY;
                if (opt_bool(opts, "nomutex", false)) flags |= SQLITE_OPEN_NOMUTEX;
                if (opt_bool(opts, "fullmutex", false)) flags |= SQLITE_OPEN_FULLMUTEX;
            }
            // A mask of zero would open nothing, so the default pair stands in
            // for it rather than answering an unreadable handle.
            if ((flags & 0xFF) == 0) flags |= SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
            return sqlite_open_handle(path, flags, "sqlite.openWith");
        }
        case M_SQLITE_CLOSE: {
            sqlite3 *db = db_of(a0, "sqlite.close");
            if (!db) return V_UNDEF;
            int handle = (int)tandem_to_number(a0, "sqlite.close", 0, 0);
            // close_v2 defers while statements are still open, so a program
            // that forgot finalize does not leak or crash; the handle is gone
            // either way.
            sqlite3_close_v2(db);
            g_dbs[handle - 1].db = NULL;
            g_dbs[handle - 1].open = false;
            g_dbs[handle - 1].last_code = 0;
            return V_UNDEF;
        }
        case M_SQLITE_EXEC: {
            sqlite3 *db = db_of(a0, "sqlite.exec");
            if (!db) return V_UNDEF;
            if (argc < 2 || !is_str(a1)) {
                tandem_throw(tandem_error_new("sqlite.exec expects a SQL string"));
                return V_UNDEF;
            }
            if (refuse_sql_keyword_case("sqlite.exec", str_view(a1)->data)) return V_UNDEF;
            char *err = NULL;
            int rc = sqlite3_exec(db, str_view(a1)->data, NULL, NULL, &err);
            if (rc != SQLITE_OK) {
                note_failure((int)tandem_to_number(a0, "sqlite.exec", 0, 0),
                             sqlite3_extended_errcode(db));
                char msg[600];
                snprintf(msg, sizeof msg, "sqlite.exec: %s", err ? err : sqlite3_errmsg(db));
                sqlite3_free(err);
                tandem_throw(tandem_error_new(msg));
                return V_UNDEF;
            }
            // The reference answers nothing here: node's DatabaseSync.exec
            // returns no results and better-sqlite3's db.exec returns the
            // database for chaining. A change count would be sqlite3_changes,
            // which still describes the last write when the statement was a
            // read, so the count belongs to sqlite.changes and nowhere else.
            return V_UNDEF;
        }
        case M_SQLITE_PREPARE: {
            sqlite3 *db = db_of(a0, "sqlite.prepare");
            if (!db) return V_UNDEF;
            if (argc < 2 || !is_str(a1)) {
                tandem_throw(tandem_error_new("sqlite.prepare expects a SQL string"));
                return V_UNDEF;
            }
            if (refuse_sql_keyword_case("sqlite.prepare", str_view(a1)->data)) return V_UNDEF;
            sqlite3_stmt *stmt = NULL;
            int rc = sqlite3_prepare_v2(db, str_view(a1)->data, -1, &stmt, NULL);
            if (rc != SQLITE_OK) {
                note_failure((int)tandem_to_number(a0, "sqlite.prepare", 0, 0),
                             sqlite3_extended_errcode(db));
                char msg[600];
                snprintf(msg, sizeof msg, "sqlite.prepare: %s", sqlite3_errmsg(db));
                tandem_throw(tandem_error_new(msg));
                return V_UNDEF;
            }
            int dbh = (int)tandem_to_number(a0, "sqlite.prepare", 0, 0);
            for (int i = 0; i < SQLITE_MAX_STMT; i++) {
                if (g_stmts[i].open) continue;
                g_stmts[i].stmt = stmt;
                g_stmts[i].db = dbh;
                g_stmts[i].open = true;
                return from_double((double)(i + 1));
            }
            sqlite3_finalize(stmt);
            tandem_throw(tandem_error_new("sqlite.prepare: too many open statements"));
            return V_UNDEF;
        }
        case M_SQLITE_BIND: {
            sqlite3_stmt *stmt = stmt_of(a0, "sqlite.bind");
            if (!stmt) return V_UNDEF;
            double handle = tandem_to_number(a0, "sqlite.bind", 0, 0);
            // Binding after the last row is how a prepared statement is reused
            // for a second pass; SQLite needs a reset first, and a bind is the
            // first call of that pass.
            if (g_stmts[(int)handle - 1].done) {
                sqlite3_reset(stmt);
                g_stmts[(int)handle - 1].done = false;
            }
            double index = tandem_to_number(a1, "sqlite.bind", 0, 0);
            Value v = argc > 2 ? a2 : V_UNDEF;
            int rc;
            if (is_arr(v)) {
                // A blob is its bytes, the same array `net.recvBytes` answers.
                double dn = tandem_array_length(v);
                if (!(dn >= 0) || dn > (double)(256 << 20)) {
                    tandem_throw(tandem_error_new(
                        "sqlite.bind: the blob array is not a byte sequence"));
                    return V_UNDEF;
                }
                size_t n = (size_t)dn;
                unsigned char *bytes = (unsigned char *)malloc(n ? n : 1);
                if (!bytes) tandem_panic("out of memory", 0, 0);
                for (size_t i = 0; i < n; i++) {
                    double d = to_double(tandem_array_get(v, (double)i));
                    if (!(d >= 0 && d <= 255) || d != (double)(int)d) {
                        free(bytes);
                        char msg[200];
                        snprintf(msg, sizeof msg,
                                 "sqlite.bind(%d): byte %zu must be an integer from 0 to 255",
                                 (int)index, i);
                        tandem_throw(tandem_error_new(msg));
                        return V_UNDEF;
                    }
                    bytes[i] = (unsigned char)d;
                }
                rc = sqlite3_bind_blob(stmt, (int)index, bytes, (int)n, SQLITE_TRANSIENT);
                free(bytes);
            } else if (is_num(v)) {
                double d = to_double(v);
                if (d == (double)(long long)d)
                    rc = sqlite3_bind_int64(stmt, (int)index, (long long)d);
                else rc = sqlite3_bind_double(stmt, (int)index, d);
            } else if (is_str(v)) {
                Str *s = str_view(v);
                rc = sqlite3_bind_text(stmt, (int)index, s->data, (int)s->len,
                                       SQLITE_TRANSIENT);
            } else if (v == V_NULL || v == V_UNDEF) {
                rc = sqlite3_bind_null(stmt, (int)index);
            } else if (v == V_TRUE || v == V_FALSE) {
                rc = sqlite3_bind_int(stmt, (int)index, v == V_TRUE ? 1 : 0);
            } else {
                tandem_throw(tandem_error_new(
                    "sqlite.bind expects a number, string, boolean, null or a byte array"));
                return V_UNDEF;
            }
            if (rc != SQLITE_OK) {
                note_failure(g_stmts[(int)handle - 1].db, rc);
                char msg[300];
                snprintf(msg, sizeof msg, "sqlite.bind(%d): %s", (int)index,
                         sqlite3_errstr(rc));
                tandem_throw(tandem_error_new(msg));
                return V_UNDEF;
            }
            return V_UNDEF;
        }
        case M_SQLITE_STEP: {
            sqlite3_stmt *stmt = stmt_of(a0, "sqlite.step");
            if (!stmt) return V_UNDEF;
            int rc = sqlite3_step(stmt);
            int handle = (int)tandem_to_number(a0, "sqlite.step", 0, 0);
            if (rc == SQLITE_ROW) {
                g_stmts[handle - 1].done = false;
                return V_TRUE;
            }
            if (rc == SQLITE_DONE) {
                g_stmts[handle - 1].done = true;
                return V_FALSE;
            }
            {
                char msg[400];
                snprintf(msg, sizeof msg, "sqlite.step: %s",
                         sqlite3_errmsg(sqlite3_db_handle(stmt)));
                note_failure(g_stmts[handle - 1].db,
                             sqlite3_extended_errcode(sqlite3_db_handle(stmt)));
                tandem_throw(tandem_error_new(msg));
            }
            return V_UNDEF;
        }
        case M_SQLITE_COLUMN: {
            sqlite3_stmt *stmt = stmt_of(a0, "sqlite.column");
            if (!stmt) return V_UNDEF;
            double index = tandem_to_number(a1, "sqlite.column", 0, 0);
            int col = (int)index;
            if (col < 0 || col >= sqlite3_column_count(stmt)) {
                char msg[160];
                snprintf(msg, sizeof msg,
                         "sqlite.column: column %d is out of range for %d columns",
                         col, sqlite3_column_count(stmt));
                tandem_throw(tandem_error_new(msg));
                return V_UNDEF;
            }
            switch (sqlite3_column_type(stmt, col)) {
                case SQLITE_INTEGER:
                    return from_double((double)sqlite3_column_int64(stmt, col));
                case SQLITE_FLOAT: return from_double(sqlite3_column_double(stmt, col));
                case SQLITE_TEXT: {
                    const unsigned char *text = sqlite3_column_text(stmt, col);
                    int n = sqlite3_column_bytes(stmt, col);
                    return tandem_str_new((const char *)text, (size_t)n);
                }
                case SQLITE_BLOB: {
                    const void *blob = sqlite3_column_blob(stmt, col);
                    int n = sqlite3_column_bytes(stmt, col);
                    return tandem_str_new((const char *)blob, (size_t)n);
                }
                default: return V_NULL;
            }
        }
        case M_SQLITE_COLUMN_TYPE: {
            sqlite3_stmt *stmt = stmt_of(a0, "sqlite.columnType");
            if (!stmt) return V_UNDEF;
            int col = (int)tandem_to_number(a1, "sqlite.columnType", 0, 0);
            const char *name = column_type_name(sqlite3_column_type(stmt, col));
            return tandem_str_new(name, strlen(name));
        }
        case M_SQLITE_FINALIZE: {
            sqlite3_stmt *stmt = stmt_of(a0, "sqlite.finalize");
            if (!stmt) return V_UNDEF;
            int handle = (int)tandem_to_number(a0, "sqlite.finalize", 0, 0);
            sqlite3_finalize(stmt);
            g_stmts[handle - 1].stmt = NULL;
            g_stmts[handle - 1].open = false;
            return V_UNDEF;
        }
        case M_SQLITE_LAST_INSERT_ROWID: {
            sqlite3 *db = db_of(a0, "sqlite.lastInsertRowid");
            if (!db) return V_UNDEF;
            return from_double((double)sqlite3_last_insert_rowid(db));
        }
        case M_SQLITE_CHANGES: {
            sqlite3 *db = db_of(a0, "sqlite.changes");
            if (!db) return V_UNDEF;
            return from_double((double)sqlite3_changes(db));
        }
        case M_SQLITE_ERRMSG: {
            sqlite3 *db = db_of(a0, "sqlite.errmsg");
            if (!db) return V_UNDEF;
            const char *msg = sqlite3_errmsg(db);
            return tandem_str_new(msg, strlen(msg));
        }
        case M_SQLITE_COLUMN_COUNT: {
            sqlite3_stmt *stmt = stmt_of(a0, "sqlite.columnCount");
            if (!stmt) return V_UNDEF;
            return from_double((double)sqlite3_column_count(stmt));
        }
        case M_SQLITE_COLUMN_NAME: {
            sqlite3_stmt *stmt = stmt_of(a0, "sqlite.columnName");
            if (!stmt) return V_UNDEF;
            double index = tandem_to_number(a1, "sqlite.columnName", 0, 0);
            int col = (int)index;
            if (col < 0 || col >= sqlite3_column_count(stmt)) {
                char msg[160];
                snprintf(msg, sizeof msg,
                         "sqlite.columnName: column %d is out of range for %d columns",
                         col, sqlite3_column_count(stmt));
                tandem_throw(tandem_error_new(msg));
                return V_UNDEF;
            }
            const char *name = sqlite3_column_name(stmt, col);
            if (!name) return tandem_str_new("", 0);
            return tandem_str_new(name, strlen(name));
        }
        case M_SQLITE_COLUMN_BLOB: {
            // The bytes of a blob column. `column` answers a blob as a string
            // of its bytes, which is what the reference does, and that string
            // is not safe to index as text: this door answers the same bytes
            // as the 0..255 array a blob is written with.
            sqlite3_stmt *stmt = stmt_of(a0, "sqlite.columnBlob");
            if (!stmt) return V_UNDEF;
            double index = tandem_to_number(a1, "sqlite.columnBlob", 0, 0);
            int col = (int)index;
            if (col < 0 || col >= sqlite3_column_count(stmt)) {
                char msg[160];
                snprintf(msg, sizeof msg,
                         "sqlite.columnBlob: column %d is out of range for %d columns",
                         col, sqlite3_column_count(stmt));
                tandem_throw(tandem_error_new(msg));
                return V_UNDEF;
            }
            if (sqlite3_column_type(stmt, col) != SQLITE_BLOB) {
                tandem_throw(tandem_error_new("sqlite.columnBlob: the column is not a blob"));
                return V_UNDEF;
            }
            const void *blob = sqlite3_column_blob(stmt, col);
            int n = sqlite3_column_bytes(stmt, col);
            Value out = tandem_array_new((size_t)(n > 0 ? n : 0));
            const unsigned char *bytes = (const unsigned char *)blob;
            for (int i = 0; i < n; i++) tandem_array_push(out, from_double((double)bytes[i]));
            return out;
        }
        case M_SQLITE_COLUMN_DECLTYPE: {
            // The type the column was declared with, which is what a reader
            // writing `select total from t` expects to see, and is often empty:
            // an expression has no declared type, and sqlite answers "".
            sqlite3_stmt *stmt = stmt_of(a0, "sqlite.columnDeclType");
            if (!stmt) return V_UNDEF;
            double index = tandem_to_number(a1, "sqlite.columnDeclType", 0, 0);
            int col = (int)index;
            if (col < 0 || col >= sqlite3_column_count(stmt)) {
                char msg[160];
                snprintf(msg, sizeof msg,
                         "sqlite.columnDeclType: column %d is out of range for %d columns",
                         col, sqlite3_column_count(stmt));
                tandem_throw(tandem_error_new(msg));
                return V_UNDEF;
            }
            const char *type = sqlite3_column_decltype(stmt, col);
            if (!type) return tandem_str_new("", 0);
            return tandem_str_new(type, strlen(type));
        }
        case M_SQLITE_RESET: {
            sqlite3_stmt *stmt = stmt_of(a0, "sqlite.reset");
            if (!stmt) return V_UNDEF;
            int rc = sqlite3_reset(stmt);
            int handle = (int)tandem_to_number(a0, "sqlite.reset", 0, 0);
            g_stmts[handle - 1].done = false;
            if (rc != SQLITE_OK) {
                note_failure(g_stmts[handle - 1].db, rc);
                char msg[300];
                snprintf(msg, sizeof msg, "sqlite.reset: %s", sqlite3_errstr(rc));
                tandem_throw(tandem_error_new(msg));
            }
            return V_UNDEF;
        }
        case M_SQLITE_BIND_COUNT: {
            sqlite3_stmt *stmt = stmt_of(a0, "sqlite.bindCount");
            if (!stmt) return V_UNDEF;
            return from_double((double)sqlite3_bind_parameter_count(stmt));
        }
        case M_SQLITE_ERROR_CODE: {
            sqlite3 *db = db_of(a0, "sqlite.errorCode");
            if (!db) return V_UNDEF;
            int handle = (int)tandem_to_number(a0, "sqlite.errorCode", 0, 0);
            return from_double((double)g_dbs[handle - 1].last_code);
        }
        case M_SQLITE_ERROR_NAME: {
            sqlite3 *db = db_of(a0, "sqlite.errorName");
            if (!db) return V_UNDEF;
            int handle = (int)tandem_to_number(a0, "sqlite.errorName", 0, 0);
            const char *name = extended_name(g_dbs[handle - 1].last_code);
            return tandem_str_new(name, strlen(name));
        }
        case M_SQLITE_AVAILABLE: return V_TRUE;
        case M_SQLITE_VERSION: {
            const char *v = sqlite3_libversion();
            return tandem_str_new(v, strlen(v));
        }
        default: break;
    }
    tandem_panic("Type error: unknown sqlite method", 0, 0);
    return V_UNDEF;
}

#endif
