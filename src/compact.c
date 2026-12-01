#include <stdlib.h>
#include <string.h>

#include "db.h"

/* Merge every segment into one covering all their WAL generations. Order of durable steps:
 *   1. write the merged segment (synced, renamed into place, directory synced);
 *   2. delete the old segments, then sync the directory.
 * A power cut before 1 completes leaves the old segments (and maybe a .tmp, removed on open).
 * A cut during 2 leaves the merged segment plus some old ones, which recovery deletes because
 * the merged segment's generation range covers theirs. */
int tsdb_compact(tsdb_t *db) {
    if (db->failed) return TSDB_EFAILED;
    if (db->nsegs < 2) return TSDB_OK;
    uint64_t lo = db->segs[0].gen_lo, hi = db->segs[0].gen_hi;
    for (uint32_t i = 1; i < db->nsegs; i++) {
        if (db->segs[i].gen_lo < lo) lo = db->segs[i].gen_lo;
        if (db->segs[i].gen_hi > hi) hi = db->segs[i].gen_hi;
    }
    seg_input *in = calloc(db->nseries ? db->nseries : 1, sizeof *in);
    if (!in) return TSDB_ENOMEM;
    int rc = TSDB_OK;
    for (uint32_t id = 1; id <= db->nseries && rc == TSDB_OK; id++) {
        in[id - 1].id = id;
        in[id - 1].name = db->series[id - 1].name;
        rc = db_collect(db, id, INT64_MIN, INT64_MAX, 0, (tsdb_point **)&in[id - 1].pts, &in[id - 1].n);
    }
    char name[64], tmp[4096], path[4096];
    if (rc == TSDB_OK) {
        int ok = seg_file_name(name, sizeof name, lo, hi) == 0 && db_path(db, path, sizeof path, name) == 0 &&
                 db_path(db, tmp, sizeof tmp, "compact.tmp") == 0 &&
                 segment_write(db->io, db->dir, tmp, path, lo, hi, in, db->nseries) == 0;
        if (!ok) rc = TSDB_EIO;
    }
    for (uint32_t i = 0; i < db->nseries; i++) free((void *)in[i].pts);
    free(in);
    if (rc != TSDB_OK) {
        db->failed = rc == TSDB_EIO;
        return rc;
    }

    segment_t merged;
    if (segment_open(db->io, path, &merged) != 0) return (db->failed = 1, TSDB_EIO);
    for (uint32_t i = 0; i < db->nsegs; i++) {
        char old[64], old_path[4096];
        segment_t *s = &db->segs[i];
        int same = s->gen_lo == lo && s->gen_hi == hi;  /* replaced by the rename itself */
        if (seg_file_name(old, sizeof old, s->gen_lo, s->gen_hi) != 0 ||
            db_path(db, old_path, sizeof old_path, old) != 0)
            rc = TSDB_EIO;
        segment_close(s);
        if (!same && rc == TSDB_OK && db->io->unlink(db->io, old_path) != 0) rc = TSDB_EIO;
    }
    db->segs[0] = merged;
    db->nsegs = 1;
    if (rc == TSDB_OK && db->io->sync_dir(db->io, db->dir) != 0) rc = TSDB_EIO;
    if (rc != TSDB_OK) db->failed = 1;
    return rc;
}
