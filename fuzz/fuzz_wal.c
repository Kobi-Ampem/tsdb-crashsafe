/* Fuzz target: arbitrary bytes as the WAL file of a database, then open, query and close.
 * Whatever the bytes, opening must either fail cleanly or give a working database. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "faultfs.h"
#include "tsdb.h"

/* Which valid file the local driver starts mutating from: 0 a WAL, 1 a segment. */
int fuzz_seed_kind(void) { return 0; }

/* How far inputs get, reported by the local driver. */
static unsigned long inputs, opened, records;
static int accepted;  /* the last input opened and recovered at least one point */

int fuzz_last_accepted(void) { return accepted; }

void fuzz_report(void) {
    printf("wal: %lu inputs, %lu opened, %lu points recovered\n", inputs, opened, records);
}

static int count_points(int64_t ts, double v, void *ctx) {
    (void)ts, (void)v, (void)ctx;
    records++;
    return 0;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    inputs++;
    accepted = 0;
    unsigned long before = records;
    faultfs *fs = faultfs_new();
    tsdb_io *io = faultfs_io(fs);
    int fd;
    io->open(io, "/db/wal-000001.log", 1, &fd);
    io->append(io, fd, data, size);
    io->close(io, fd);
    tsdb_options opt = {.io = io, .flush_points = 64};
    tsdb_t *db = tsdb_open("/db", &opt);
    if (db) {
        opened++;
        for (uint32_t id = 1; id <= 8; id++) tsdb_query(db, id, INT64_MIN, INT64_MAX, count_points, NULL);
        accepted = records > before;
        uint32_t id;
        if (tsdb_series(db, "fuzz", &id) == TSDB_OK)
            for (int i = 0; i < 100; i++) tsdb_write(db, id, i, i);  /* forces a flush */
        tsdb_close(db);
    }
    faultfs_free(fs);
    return 0;
}
