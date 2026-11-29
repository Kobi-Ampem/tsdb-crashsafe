#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codec.h"
#include "db.h"

#define POINT_PAYLOAD 20  /* u32 series id, i64 timestamp, f64 value */

int db_path(const tsdb_t *db, char *buf, size_t cap, const char *name) {
    int n = snprintf(buf, cap, "%s/%s", db->dir, name);
    return (n < 0 || (size_t)n >= cap) ? -1 : 0;
}

static int add_series(tsdb_t *db, const char *name, size_t len) {
    if (db->nseries == db->cap_series) {
        uint32_t cap = db->cap_series ? db->cap_series * 2 : 16;
        series_t *s = realloc(db->series, cap * sizeof *s);
        if (!s) return -1;
        db->series = s;
        db->cap_series = cap;
    }
    series_t *s = &db->series[db->nseries];
    memset(s, 0, sizeof *s);
    s->name = malloc(len + 1);
    if (!s->name) return -1;
    memcpy(s->name, name, len);
    s->name[len] = '\0';
    db->nseries++;
    return 0;
}

/* Replays one WAL record into memory. Records refer to series by id, and a series record
 * always comes before any point that uses it, so ids are assigned in the same order again. */
static int replay_record(uint8_t type, const uint8_t *p, uint32_t len, void *arg) {
    tsdb_t *db = arg;
    if (type == WAL_SERIES) {
        if (len < 5 || len - 4 > TSDB_MAX_NAME) return -1;
        if (get_u32(p) != db->nseries + 1) return -1;
        return add_series(db, (const char *)p + 4, len - 4);
    }
    if (type == WAL_POINT) {
        if (len != POINT_PAYLOAD) return -1;
        uint32_t id = get_u32(p);
        if (id == 0 || id > db->nseries) return -1;
        return memtable_put(&db->series[id - 1].mem, (int64_t)get_u64(p + 4), bits_f64(get_u64(p + 12)));
    }
    return -1;
}

static void free_db(tsdb_t *db) {
    for (uint32_t i = 0; i < db->nseries; i++) {
        free(db->series[i].name);
        memtable_free(&db->series[i].mem);
    }
    free(db->series);
    free(db->dir);
    free(db);
}

tsdb_t *tsdb_open(const char *dir, const tsdb_options *opt) {
    tsdb_t *db = calloc(1, sizeof *db);
    if (!db) return NULL;
    if (opt) db->opt = *opt;
    db->io = db->opt.io ? db->opt.io : tsdb_io_posix();
    db->dir = strdup(dir);
    if (!db->dir || db->io->mkdir(db->io, dir) != 0) goto fail;
    db->wal_gen = 1;
    char path[4096];
    if (db_path(db, path, sizeof path, "wal-000001.log") != 0) goto fail;
    if (wal_recover(db->io, path, replay_record, db, &db->wal, &db->recovered_dropped) != 0) goto fail;
    /* The WAL file may have just been created: make its name durable before relying on it. */
    if (db->io->sync_dir(db->io, dir) != 0) {
        wal_close(&db->wal);
        goto fail;
    }
    return db;
fail:
    free_db(db);
    return NULL;
}

static int fail_io(tsdb_t *db) {
    db->failed = 1;
    return TSDB_EIO;
}

int tsdb_series(tsdb_t *db, const char *name, uint32_t *id) {
    if (db->failed) return TSDB_EFAILED;
    size_t len = strlen(name);
    if (len == 0 || len > TSDB_MAX_NAME) return TSDB_EINVAL;
    for (uint32_t i = 0; i < db->nseries; i++) {
        if (strcmp(db->series[i].name, name) == 0) {
            *id = i + 1;
            return TSDB_OK;
        }
    }
    uint8_t rec[4 + TSDB_MAX_NAME];
    put_u32(rec, db->nseries + 1);
    memcpy(rec + 4, name, len);
    if (wal_append(&db->wal, WAL_SERIES, rec, (uint32_t)(4 + len)) != 0) return fail_io(db);
    if (add_series(db, name, len) != 0) return TSDB_ENOMEM;
    *id = db->nseries;
    return TSDB_OK;
}

int tsdb_write(tsdb_t *db, uint32_t id, int64_t ts_ms, double value) {
    if (db->failed) return TSDB_EFAILED;
    if (id == 0 || id > db->nseries) return TSDB_EINVAL;
    uint8_t rec[POINT_PAYLOAD];
    put_u32(rec, id);
    put_u64(rec + 4, (uint64_t)ts_ms);
    put_u64(rec + 12, f64_bits(value));
    if (wal_append(&db->wal, WAL_POINT, rec, sizeof rec) != 0) return fail_io(db);
    if (memtable_put(&db->series[id - 1].mem, ts_ms, value) != 0) return TSDB_ENOMEM;
    if (db->opt.sync_mode == TSDB_SYNC_EVERY_WRITE) return tsdb_sync(db);
    return TSDB_OK;
}

int tsdb_sync(tsdb_t *db) {
    if (db->failed) return TSDB_EFAILED;
    return wal_sync(&db->wal) == 0 ? TSDB_OK : fail_io(db);
}

int tsdb_close(tsdb_t *db) {
    if (!db) return TSDB_OK;
    int rc = db->failed ? TSDB_EFAILED : tsdb_sync(db);
    if (wal_close(&db->wal) != 0 && rc == TSDB_OK) rc = TSDB_EIO;
    free_db(db);
    return rc;
}
