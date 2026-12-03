/* The few SQLite functions the baseline uses. With the development headers installed (as in
 * CI) the real header is used; without them (this laptop has only the runtime library), these
 * declarations from SQLite's stable C API stand in for it. */
#ifndef SQLITE_API_SHIM_H
#define SQLITE_API_SHIM_H

#if defined(__has_include) && __has_include(<sqlite3.h>)
#include <sqlite3.h>
#else
#include <stdint.h>
typedef struct sqlite3 sqlite3;
typedef struct sqlite3_stmt sqlite3_stmt;
#define SQLITE_OK 0
#define SQLITE_ROW 100
#define SQLITE_DONE 101
int sqlite3_open(const char *filename, sqlite3 **db);
int sqlite3_close(sqlite3 *db);
int sqlite3_exec(sqlite3 *db, const char *sql, int (*cb)(void *, int, char **, char **), void *arg,
                 char **errmsg);
int sqlite3_prepare_v2(sqlite3 *db, const char *sql, int n, sqlite3_stmt **stmt, const char **tail);
int sqlite3_bind_int64(sqlite3_stmt *stmt, int i, int64_t v);
int sqlite3_bind_double(sqlite3_stmt *stmt, int i, double v);
int sqlite3_step(sqlite3_stmt *stmt);
int sqlite3_reset(sqlite3_stmt *stmt);
int sqlite3_finalize(sqlite3_stmt *stmt);
const char *sqlite3_errmsg(sqlite3 *db);
const char *sqlite3_libversion(void);
#endif

#endif
