/* tsdb-crashsafe: an embeddable time-series store that keeps every acknowledged write through
 * a power cut.
 *
 * A point is acknowledged once tsdb_sync() has returned TSDB_OK after it was written (or once
 * tsdb_write() returns, with TSDB_SYNC_EVERY_WRITE). For the same series and timestamp, the
 * last write wins. */
#ifndef TSDB_H
#define TSDB_H

#include <stdint.h>

#define TSDB_VERSION "0.1.0"

enum {
    TSDB_OK = 0,
    TSDB_EIO = -1,      /* a file operation failed */
    TSDB_EINVAL = -2,   /* bad argument, such as an unknown series id */
    TSDB_ENOMEM = -3,
    TSDB_EFAILED = -4,  /* an earlier I/O error stopped the database; reopen it to recover */
};

typedef enum {
    TSDB_SYNC_MANUAL = 0,      /* durable at each tsdb_sync() */
    TSDB_SYNC_EVERY_WRITE = 1, /* durable when tsdb_write() returns (slow) */
} tsdb_sync_mode;

struct tsdb_io;

typedef struct {
    tsdb_sync_mode sync_mode;
    struct tsdb_io *io;     /* NULL for the real filesystem; tests pass a fault-injecting one */
    uint32_t flush_points;  /* points held in memory before writing a segment; 0 = 65536 */
    uint32_t max_segments;  /* compact automatically when a flush makes more than this; 0 = 8 */
    int64_t retention_ms;   /* compaction drops points older than the newest one by more than
                               this; 0 keeps everything. Measured from the data, not the clock,
                               so a device with a wrong clock cannot delete its own history. */
} tsdb_options;

typedef struct tsdb tsdb_t;

typedef int (*tsdb_point_cb)(int64_t ts_ms, double value, void *ctx);

const char *tsdb_version(void);

/* Opens (creating if needed) the database in dir and recovers whatever survived. NULL on
 * failure; opt may be NULL for the defaults. */
tsdb_t *tsdb_open(const char *dir, const tsdb_options *opt);

/* Looks up a series by name, creating it if new. Names are 1 to 255 bytes. */
int tsdb_series(tsdb_t *db, const char *name, uint32_t *id);

int tsdb_write(tsdb_t *db, uint32_t id, int64_t ts_ms, double value);
int tsdb_sync(tsdb_t *db);

/* Calls cb(ts, value, ctx) for each point of the series with from_ms <= ts <= to_ms, in
 * timestamp order. If cb returns non-zero the query stops early and returns that value. */
int tsdb_query(tsdb_t *db, uint32_t id, int64_t from_ms, int64_t to_ms, tsdb_point_cb cb,
               void *ctx);

/* Merges all segments into one, dropping points outside the retention window. Runs
 * automatically after flushes; callable at any time. */
int tsdb_compact(tsdb_t *db);

/* Syncs and frees everything. Returns the result of the final sync. */
int tsdb_close(tsdb_t *db);

#endif
