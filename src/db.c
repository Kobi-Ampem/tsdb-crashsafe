#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "codec.h"
#include "db.h"

#define POINT_PAYLOAD 20  /* u32 series id, i64 timestamp, f64 value */
#define DEFAULT_FLUSH_POINTS 65536
#define DEFAULT_MAX_SEGMENTS 8

int db_path(const tsdb_t *db, char *buf, size_t cap, const char *name) {
    int n = snprintf(buf, cap, "%s/%s", db->dir, name);
    return (n < 0 || (size_t)n >= cap) ? -1 : 0;
}

int wal_file_name(char *buf, size_t cap, uint64_t gen) {
    int n = snprintf(buf, cap, "wal-%06" PRIu64 ".log", gen);
    return (n < 0 || (size_t)n >= cap) ? -1 : 0;
}

int seg_file_name(char *buf, size_t cap, uint64_t lo, uint64_t hi) {
    int n = snprintf(buf, cap, "seg-%06" PRIu64 "-%06" PRIu64 ".tsd", lo, hi);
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
        uint32_t id = get_u32(p);
        if (id == 0) return -1;
        if (id <= db->nseries) {  /* already known from a segment's name table */
            series_t *s = &db->series[id - 1];
            return (strlen(s->name) == len - 4 && memcmp(s->name, p + 4, len - 4) == 0) ? 0 : -1;
        }
        if (id != db->nseries + 1) return -1;
        return add_series(db, (const char *)p + 4, len - 4);
    }
    if (type == WAL_POINT) {
        if (len != POINT_PAYLOAD) return -1;
        uint32_t id = get_u32(p);
        if (id == 0 || id > db->nseries) return -1;
        size_t before = db->series[id - 1].mem.len;
        if (memtable_put(&db->series[id - 1].mem, (int64_t)get_u64(p + 4), bits_f64(get_u64(p + 12))) != 0)
            return -1;
        db->mem_points += db->series[id - 1].mem.len - before;
        return 0;
    }
    return -1;
}

static void free_db(tsdb_t *db) {
    for (uint32_t i = 0; i < db->nseries; i++) {
        free(db->series[i].name);
        memtable_free(&db->series[i].mem);
    }
    for (uint32_t i = 0; i < db->nsegs; i++) segment_close(&db->segs[i]);
    free(db->segs);
    free(db->series);
    free(db->dir);
    free(db);
}

/* --- Recovery ------------------------------------------------------------------------- */

typedef struct {
    uint64_t *wals;
    uint32_t nwals;
    uint64_t (*segs)[2];
    uint32_t nsegs;
    char **tmps;
    uint32_t ntmps;
    int bad;
} listing_t;

static int collect(const char *name, void *arg) {
    listing_t *l = arg;
    uint64_t a, b;
    char tail;
    size_t len = strlen(name);
    if (sscanf(name, "wal-%" SCNu64 ".lo%c", &a, &tail) == 2 && tail == 'g' && len >= 8) {
        uint64_t *g = realloc(l->wals, (l->nwals + 1) * sizeof *g);
        if (!g) return (l->bad = 1);
        l->wals = g;
        l->wals[l->nwals++] = a;
    } else if (sscanf(name, "seg-%" SCNu64 "-%" SCNu64 ".ts%c", &a, &b, &tail) == 3 && tail == 'd') {
        uint64_t (*g)[2] = realloc(l->segs, (l->nsegs + 1) * sizeof *g);
        if (!g) return (l->bad = 1);
        l->segs = g;
        l->segs[l->nsegs][0] = a;
        l->segs[l->nsegs][1] = b;
        l->nsegs++;
    } else if (len > 4 && strcmp(name + len - 4, ".tmp") == 0) {
        char **g = realloc(l->tmps, (l->ntmps + 1) * sizeof *g);
        if (!g) return (l->bad = 1);
        l->tmps = g;
        l->tmps[l->ntmps++] = strdup(name);
    }
    return 0;
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static int cmp_range(const void *a, const void *b) {
    const uint64_t *x = a, *y = b;
    return x[0] != y[0] ? (x[0] > y[0]) - (x[0] < y[0]) : (x[1] > y[1]) - (x[1] < y[1]);
}

static int unlink_name(tsdb_t *db, const char *name) {
    char path[4096];
    return db_path(db, path, sizeof path, name) == 0 ? db->io->unlink(db->io, path) : -1;
}

/* Loads the names of a segment's series, which must agree with what is already known. */
static int load_names(tsdb_t *db, const segment_t *s) {
    for (uint32_t i = 0; i < s->nnames; i++) {
        uint32_t id = s->names[i].id;
        if (id == 0) return -1;
        while (db->nseries < id - 1) return -1;  /* ids are dense: 1..n */
        if (id <= db->nseries) {
            if (strcmp(db->series[id - 1].name, s->names[i].name) != 0) return -1;
        } else if (add_series(db, s->names[i].name, strlen(s->names[i].name)) != 0) {
            return -1;
        }
    }
    return 0;
}

static int recover(tsdb_t *db) {
    listing_t l = {0};
    int rc = -1, changed = 0;
    if (db->io->list(db->io, db->dir, collect, &l) != 0 || l.bad) goto out;

    /* Temporary files are half-written segments from before a crash. */
    for (uint32_t i = 0; i < l.ntmps; i++) {
        if (unlink_name(db, l.tmps[i]) != 0) goto out;
        db->recovered_tmps++;
        changed = 1;
    }

    /* Segments: drop any whose generations are covered by another (left behind by a crash
     * during compaction), then open the rest oldest first. */
    if (l.nsegs) qsort(l.segs, l.nsegs, sizeof *l.segs, cmp_range);
    uint64_t max_hi = 0;
    db->segs = calloc(l.nsegs ? l.nsegs : 1, sizeof *db->segs);
    if (!db->segs) goto out;
    for (uint32_t i = 0; i < l.nsegs; i++) {
        char name[64], path[4096];
        int covered = 0;
        for (uint32_t j = 0; j < l.nsegs; j++)
            if (j != i && l.segs[j][0] <= l.segs[i][0] && l.segs[i][1] <= l.segs[j][1] &&
                (l.segs[j][1] - l.segs[j][0] > l.segs[i][1] - l.segs[i][0]))
                covered = 1;
        if (seg_file_name(name, sizeof name, l.segs[i][0], l.segs[i][1]) != 0) goto out;
        if (covered) {
            if (unlink_name(db, name) != 0) goto out;
            db->recovered_covered++;
            changed = 1;
            continue;
        }
        if (db_path(db, path, sizeof path, name) != 0) goto out;
        segment_t *s = &db->segs[db->nsegs];
        if (segment_open(db->io, path, s) != 0) goto out;  /* complete by construction: corrupt */
        db->nsegs++;
        if (s->gen_lo != l.segs[i][0] || s->gen_hi != l.segs[i][1] || load_names(db, s) != 0) goto out;
        if (s->gen_hi > max_hi) max_hi = s->gen_hi;
    }

    /* WALs: those covered by a segment are leftovers; replay the rest in order. */
    if (l.nwals) qsort(l.wals, l.nwals, sizeof *l.wals, cmp_u64);
    db->wal_gen = max_hi + 1;
    for (uint32_t i = 0; i < l.nwals; i++) {
        char name[64];
        if (wal_file_name(name, sizeof name, l.wals[i]) != 0) goto out;
        if (l.wals[i] <= max_hi) {
            if (unlink_name(db, name) != 0) goto out;
            changed = 1;
        } else {
            db->wal_gen = l.wals[i];
        }
    }
    for (uint32_t i = 0; i < l.nwals; i++) {
        if (l.wals[i] <= max_hi) continue;
        char name[64], path[4096];
        uint64_t dropped;
        if (wal_file_name(name, sizeof name, l.wals[i]) != 0 || db_path(db, path, sizeof path, name) != 0) goto out;
        if (wal_recover(db->io, path, replay_record, db, &db->wal, &dropped) != 0) goto out;
        db->recovered_dropped += dropped;
        if (l.wals[i] != db->wal_gen && wal_close(&db->wal) != 0) goto out;
    }
    if (l.nwals == 0 || db->wal_gen > l.wals[l.nwals - 1]) {
        /* No live WAL: start the next generation. */
        char name[64], path[4096];
        uint64_t dropped;
        if (wal_file_name(name, sizeof name, db->wal_gen) != 0 || db_path(db, path, sizeof path, name) != 0) goto out;
        if (wal_recover(db->io, path, replay_record, db, &db->wal, &dropped) != 0) goto out;
        changed = 1;
    }
    /* Make the removals and any new WAL's name durable before accepting writes. */
    rc = changed && db->io->sync_dir(db->io, db->dir) != 0 ? -1 : 0;
    if (rc != 0) wal_close(&db->wal);
out:
    for (uint32_t i = 0; i < l.ntmps; i++) free(l.tmps[i]);
    free(l.tmps);
    free(l.wals);
    free(l.segs);
    return rc;
}

tsdb_t *tsdb_open(const char *dir, const tsdb_options *opt) {
    tsdb_t *db = calloc(1, sizeof *db);
    if (!db) return NULL;
    if (opt) db->opt = *opt;
    if (db->opt.flush_points == 0) db->opt.flush_points = DEFAULT_FLUSH_POINTS;
    if (db->opt.max_segments == 0) db->opt.max_segments = DEFAULT_MAX_SEGMENTS;
    db->io = db->opt.io ? db->opt.io : tsdb_io_posix();
    db->dir = strdup(dir);
    if (!db->dir || db->io->mkdir(db->io, dir) != 0 || recover(db) != 0) {
        free_db(db);
        return NULL;
    }
    return db;
}

/* --- Writing -------------------------------------------------------------------------- */

static int fail_io(tsdb_t *db) {
    db->failed = 1;
    return TSDB_EIO;
}

int db_flush(tsdb_t *db) {
    if (db->failed) return TSDB_EFAILED;
    /* 1. The segment for this generation, durable (renamed and directory synced). */
    seg_input *in = calloc(db->nseries ? db->nseries : 1, sizeof *in);
    if (!in) return TSDB_ENOMEM;
    for (uint32_t i = 0; i < db->nseries; i++)
        in[i] = (seg_input){i + 1, db->series[i].name, db->series[i].mem.pts, db->series[i].mem.len};
    char name[64], tmp[4096], path[4096];
    int ok = seg_file_name(name, sizeof name, db->wal_gen, db->wal_gen) == 0 &&
             db_path(db, path, sizeof path, name) == 0 && db_path(db, tmp, sizeof tmp, "flush.tmp") == 0 &&
             segment_write(db->io, db->dir, tmp, path, db->wal_gen, db->wal_gen, in, db->nseries) == 0;
    free(in);
    if (!ok) return fail_io(db);
    segment_t *grown = realloc(db->segs, (db->nsegs + 1) * sizeof *grown);
    if (!grown) return TSDB_ENOMEM;
    db->segs = grown;
    if (segment_open(db->io, path, &db->segs[db->nsegs]) != 0) return fail_io(db);
    db->nsegs++;

    /* 2. The next WAL generation, its name durable. 3. Only then drop the old WAL. */
    uint64_t old = db->wal_gen;
    char old_path[4096];
    uint64_t dropped;
    if (wal_close(&db->wal) != 0 || wal_file_name(name, sizeof name, old) != 0 ||
        db_path(db, old_path, sizeof old_path, name) != 0)
        return fail_io(db);
    db->wal_gen++;
    if (wal_file_name(name, sizeof name, db->wal_gen) != 0 || db_path(db, path, sizeof path, name) != 0 ||
        wal_recover(db->io, path, replay_record, db, &db->wal, &dropped) != 0 ||
        db->io->sync_dir(db->io, db->dir) != 0)
        return fail_io(db);
    if (db->io->unlink(db->io, old_path) != 0 || db->io->sync_dir(db->io, db->dir) != 0) return fail_io(db);

    for (uint32_t i = 0; i < db->nseries; i++) memtable_free(&db->series[i].mem);
    db->mem_points = 0;
    return db->nsegs > db->opt.max_segments ? tsdb_compact(db) : TSDB_OK;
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
    memtable *m = &db->series[id - 1].mem;
    size_t before = m->len;
    if (memtable_put(m, ts_ms, value) != 0) return TSDB_ENOMEM;
    db->mem_points += m->len - before;
    if (db->opt.sync_mode == TSDB_SYNC_EVERY_WRITE) {
        int rc = tsdb_sync(db);
        if (rc != TSDB_OK) return rc;
    }
    if (db->mem_points >= db->opt.flush_points) return db_flush(db);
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
