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

#define SQLITE_MAX_DB 16
#define SQLITE_MAX_STMT 64

typedef struct {
    sqlite3 *db;
    bool open;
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

Value tandem_sqlite_method(uint32_t id, int argc, Value a0, Value a1, Value a2) {
    switch (id) {
        case M_SQLITE_OPEN: {
            if (argc < 1 || !is_str(a0)) {
                tandem_throw(tandem_error_new("sqlite.open expects a file path or \":memory:\""));
                return V_UNDEF;
            }
            const char *path = as_str(a0)->data;
            sqlite3 *db = NULL;
            int rc = sqlite3_open_v2(path, &db,
                                     SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
            if (rc != SQLITE_OK) {
                char msg[400];
                snprintf(msg, sizeof msg, "sqlite.open '%s': %s", path,
                         db ? sqlite3_errmsg(db) : sqlite3_errstr(rc));
                if (db) sqlite3_close(db);
                tandem_throw(tandem_error_new(msg));
                return V_UNDEF;
            }
            // A statement that waits for a lock is usually the right default in
            // an embedded database: the alternative is an instant SQLITE_BUSY.
            sqlite3_busy_timeout(db, 5000);
            for (int i = 0; i < SQLITE_MAX_DB; i++) {
                if (g_dbs[i].open) continue;
                g_dbs[i].db = db;
                g_dbs[i].open = true;
                return from_double((double)(i + 1));
            }
            sqlite3_close(db);
            tandem_throw(tandem_error_new("sqlite.open: too many open databases"));
            return V_UNDEF;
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
            return V_UNDEF;
        }
        case M_SQLITE_EXEC: {
            sqlite3 *db = db_of(a0, "sqlite.exec");
            if (!db) return V_UNDEF;
            if (argc < 2 || !is_str(a1)) {
                tandem_throw(tandem_error_new("sqlite.exec expects a SQL string"));
                return V_UNDEF;
            }
            char *err = NULL;
            int rc = sqlite3_exec(db, as_str(a1)->data, NULL, NULL, &err);
            if (rc != SQLITE_OK) {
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
            sqlite3_stmt *stmt = NULL;
            int rc = sqlite3_prepare_v2(db, as_str(a1)->data, -1, &stmt, NULL);
            if (rc != SQLITE_OK) {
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
            if (is_num(v)) {
                double d = to_double(v);
                if (d == (double)(long long)d)
                    rc = sqlite3_bind_int64(stmt, (int)index, (long long)d);
                else rc = sqlite3_bind_double(stmt, (int)index, d);
            } else if (is_str(v)) {
                Str *s = as_str(v);
                rc = sqlite3_bind_text(stmt, (int)index, s->data, (int)s->len,
                                       SQLITE_TRANSIENT);
            } else if (v == V_NULL || v == V_UNDEF) {
                rc = sqlite3_bind_null(stmt, (int)index);
            } else if (v == V_TRUE || v == V_FALSE) {
                rc = sqlite3_bind_int(stmt, (int)index, v == V_TRUE ? 1 : 0);
            } else {
                tandem_throw(tandem_error_new(
                    "sqlite.bind expects a number, string, boolean or null"));
                return V_UNDEF;
            }
            if (rc != SQLITE_OK) {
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
