#ifndef TSDB_DB_H
#define TSDB_DB_H

#include "io.h"
#include "memtable.h"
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
};

/* Builds "<dir>/<name>" into buf. */
int db_path(const tsdb_t *db, char *buf, size_t cap, const char *name);

#endif
