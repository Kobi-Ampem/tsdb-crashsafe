#ifndef TSDB_SERVER_H
#define TSDB_SERVER_H

#include <stddef.h>

#include "tsdb.h"

/* The tsdbd line protocol, one command per line:
 *   PUT <series> <ts_ms> <value>   -> OK            (accepted; durable after the next SYNC)
 *   SYNC                           -> OK            (everything accepted so far is durable)
 *   QUERY <series> <from> <to>     -> "<ts> <value>" lines, then END
 *   PING                           -> PONG
 * Errors reply "ERR <reason>". Values are printed with 17 significant digits, so they parse
 * back to the same double. */

typedef struct {
    char *buf;
    size_t len, cap;
} reply_t;

/* Handles one command line (without its newline) and appends the reply to out. Returns 0,
 * -1 if the reply could not be built, or 1 if the database hit an I/O error and has stopped
 * (decision 0002): the server then exits so a supervisor can restart it, running recovery. */
int server_handle(tsdb_t *db, const char *line, reply_t *out);

/* Serves clients on the listening Unix socket listen_fd until *stop becomes non-zero. If
 * sync_ms > 0, syncs at least that often while writes are pending. */
int server_run(tsdb_t *db, int listen_fd, volatile int *stop, int sync_ms);

#endif
