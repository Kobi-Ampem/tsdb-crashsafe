/* Records with a valid checksum but impossible contents must make recovery fail cleanly,
 * never read out of bounds. (Found by fuzzing: a series record with id 0.) */
#include <string.h>

#include "codec.h"
#include "faultfs.h"
#include "test.h"
#include "tsdb.h"
#include "wal.h"

static int opens_with(const uint8_t *payload, uint32_t len, uint8_t type, int first_series) {
    faultfs *fs = faultfs_new();
    tsdb_io *io = faultfs_io(fs);
    wal_t w;
    wal_open(io, "/db/wal-000001.log", &w);
    if (first_series) {
        uint8_t rec[5];
        put_u32(rec, 1);
        rec[4] = 'a';
        wal_append(&w, WAL_SERIES, rec, 5);
    }
    wal_append(&w, type, payload, len);
    wal_close(&w);
    tsdb_options opt = {.io = io};
    tsdb_t *db = tsdb_open("/db", &opt);
    int ok = db != NULL;
    tsdb_close(db);
    faultfs_free(fs);
    return ok;
}

int main(void) {
    uint8_t rec[24];
    /* Series record with id 0, after a valid series: the case the fuzzer found. */
    put_u32(rec, 0);
    memcpy(rec + 4, "b", 1);
    CHECK(!opens_with(rec, 5, WAL_SERIES, 1));
    /* Series id skipping ahead, and a name of zero length. */
    put_u32(rec, 5);
    CHECK(!opens_with(rec, 5, WAL_SERIES, 1));
    put_u32(rec, 2);
    CHECK(!opens_with(rec, 4, WAL_SERIES, 1));
    /* A known id with a different name. */
    put_u32(rec, 1);
    memcpy(rec + 4, "z", 1);
    CHECK(!opens_with(rec, 5, WAL_SERIES, 1));
    /* Points for id 0, for an unknown series, and of the wrong length. */
    memset(rec, 0, sizeof rec);
    CHECK(!opens_with(rec, 20, WAL_POINT, 1));
    put_u32(rec, 2);
    CHECK(!opens_with(rec, 20, WAL_POINT, 1));
    put_u32(rec, 1);
    CHECK(!opens_with(rec, 19, WAL_POINT, 1));
    /* An unknown record type. */
    CHECK(!opens_with(rec, 20, 9, 1));
    /* And a good one still opens. */
    CHECK(opens_with(rec, 20, WAL_POINT, 1));
    return DONE();
}
