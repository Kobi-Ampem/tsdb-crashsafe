#ifndef TSDB_DB_H
#define TSDB_DB_H

#include "io.h"
#include "memtable.h"
#include "segment.h"
#include "tsdb.h"
#include "wal.h"

#define TSDB_MAX_NAME 255

typedef struct {
    char *name;
    memtable mem;
} series_t;

struct tsdb {
    char *dir;
    tsdb_options opt;
    tsdb_io *io;
    wal_t wal;
    uint64_t wal_gen;
    series_t *series;  /* series id n is series[n - 1] */
    uint32_t nseries, cap_series;
    int failed;        /* set by any I/O error; the database then refuses writes */
    uint64_t recovered_dropped;  /* bytes of torn WAL tail cut off when opening */
    uint32_t recovered_tmps;     /* half-written segment files removed when opening */
    uint32_t recovered_covered;  /* segments removed because a compacted one covers them */
    uint64_t mem_points;         /* points in all memtables */
    segment_t *segs;             /* open segments, oldest generation first */
    uint32_t nsegs;
};

/* Writes every memtable to a segment for the current WAL generation, starts the next
 * generation and deletes the old WAL. Called when mem_points reaches the flush limit. */
int db_flush(tsdb_t *db);

/* Points of one series in [from, to] with duplicates resolved (newest write wins), sorted by
 * timestamp; from segments only, or segments and memory. Caller frees *out. */
int db_collect(tsdb_t *db, uint32_t id, int64_t from, int64_t to, int with_memory,
               tsdb_point **out, size_t *n);

/* "<dir>/wal-<gen>.log" and "<dir>/seg-<lo>-<hi>.tsd". */
int wal_file_name(char *buf, size_t cap, uint64_t gen);
int seg_file_name(char *buf, size_t cap, uint64_t lo, uint64_t hi);

/* Builds "<dir>/<name>" into buf. */
int db_path(const tsdb_t *db, char *buf, size_t cap, const char *name);

#endif
