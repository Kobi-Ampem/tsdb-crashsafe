#define _DEFAULT_SOURCE
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "db.h"
#include "test.h"

int main(void) {
    char dir[] = "/tmp/tsdb-db-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);

    tsdb_t *db = tsdb_open(dir, NULL);
    CHECK(db != NULL);
    uint32_t temp, hum, again;
    CHECK(tsdb_series(db, "node01.temp_c", &temp) == TSDB_OK && temp == 1);
    CHECK(tsdb_series(db, "node01.humidity_pct", &hum) == TSDB_OK && hum == 2);
    CHECK(tsdb_series(db, "node01.temp_c", &again) == TSDB_OK && again == temp);
    CHECK(tsdb_series(db, "", &again) == TSDB_EINVAL);
    CHECK(tsdb_write(db, 3, 0, 1.0) == TSDB_EINVAL);
    for (int i = 0; i < 500; i++) {
        CHECK(tsdb_write(db, temp, 1700000000000 + i * 1000, 20.0 + i * 0.01) == TSDB_OK);
        CHECK(tsdb_write(db, hum, 1700000000000 + i * 1000, 60.0 - i * 0.02) == TSDB_OK);
    }
    CHECK(tsdb_write(db, temp, 1700000000000, -273.15) == TSDB_OK);  /* overwrite */
    CHECK(tsdb_close(db) == TSDB_OK);

    /* Reopen: everything comes back from the WAL, ids included. */
    db = tsdb_open(dir, NULL);
    CHECK(db != NULL);
    CHECK(db->nseries == 2 && db->recovered_dropped == 0);
    CHECK(tsdb_series(db, "node01.humidity_pct", &again) == TSDB_OK && again == hum);
    CHECK(db->series[temp - 1].mem.len == 500 && db->series[hum - 1].mem.len == 500);
    CHECK(db->series[temp - 1].mem.pts[0].value == -273.15);
    CHECK(db->series[hum - 1].mem.pts[499].value == 60.0 - 499 * 0.02);
    CHECK(tsdb_close(db) == TSDB_OK);

    /* Sync-every-write mode works the same way. */
    tsdb_options opt = {.sync_mode = TSDB_SYNC_EVERY_WRITE};
    db = tsdb_open(dir, &opt);
    CHECK(db != NULL);
    CHECK(tsdb_write(db, temp, 1800000000000, 1.0) == TSDB_OK);
    CHECK(db->wal.buf_len == 0);  /* already handed to the file and synced */
    CHECK(tsdb_close(db) == TSDB_OK);

    char path[512];
    snprintf(path, sizeof path, "%s/wal-000001.log", dir);
    unlink(path);
    rmdir(dir);
    return DONE();
}
