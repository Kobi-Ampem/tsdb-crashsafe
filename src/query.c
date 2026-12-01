#include <stdlib.h>

#include "db.h"

/* Points from every source that may hold the series, tagged with how new the source is: a
 * segment's top WAL generation, or "newest" for memory. Sorting by timestamp and then newest
 * first lets the merge keep exactly the last write for each timestamp. */
typedef struct {
    int64_t ts;
    double value;
    uint64_t age;
} tagged_t;

typedef struct {
    tagged_t *p;
    size_t len, cap;
} tagged_buf;

static int push(tagged_buf *b, int64_t ts, double v, uint64_t age) {
    if (b->len == b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 1024;
        tagged_t *g = realloc(b->p, cap * sizeof *g);
        if (!g) return -1;
        b->p = g;
        b->cap = cap;
    }
    b->p[b->len++] = (tagged_t){ts, v, age};
    return 0;
}

static int by_ts_newest_first(const void *a, const void *b) {
    const tagged_t *x = a, *y = b;
    if (x->ts != y->ts) return x->ts < y->ts ? -1 : 1;
    return (x->age < y->age) - (x->age > y->age);
}

int db_collect(tsdb_t *db, uint32_t id, int64_t from, int64_t to, int with_memory,
               tsdb_point **out, size_t *n) {
    tagged_buf all = {0};
    static int64_t ts[SEG_BLOCK_POINTS];
    static double v[SEG_BLOCK_POINTS];
    int rc = TSDB_OK;
    *out = NULL;
    *n = 0;
    for (uint32_t s = 0; s < db->nsegs && rc == TSDB_OK; s++) {
        segment_t *seg = &db->segs[s];
        for (uint32_t b = 0; b < seg->nblocks && rc == TSDB_OK; b++) {
            const seg_block *blk = &seg->blocks[b];
            if (blk->id != id || blk->max_ts < from || blk->min_ts > to) continue;
            if (segment_read_block(seg, b, ts, v) != 0) {
                rc = TSDB_EIO;
                break;
            }
            for (uint32_t k = 0; k < blk->count && rc == TSDB_OK; k++)
                if (ts[k] >= from && ts[k] <= to && push(&all, ts[k], v[k], seg->gen_hi) != 0) rc = TSDB_ENOMEM;
        }
    }
    const memtable *m = &db->series[id - 1].mem;
    for (size_t i = memtable_lower_bound(m, from); with_memory && rc == TSDB_OK && i < m->len && m->pts[i].ts <= to; i++)
        if (push(&all, m->pts[i].ts, m->pts[i].value, UINT64_MAX) != 0) rc = TSDB_ENOMEM;
    if (rc == TSDB_OK && all.len) {
        qsort(all.p, all.len, sizeof *all.p, by_ts_newest_first);
        tsdb_point *pts = malloc(all.len * sizeof *pts);
        if (!pts) {
            rc = TSDB_ENOMEM;
        } else {
            for (size_t i = 0; i < all.len; i++)
                if (i == 0 || all.p[i].ts != all.p[i - 1].ts) pts[(*n)++] = (tsdb_point){all.p[i].ts, all.p[i].value};
            *out = pts;
        }
    }
    free(all.p);
    return rc;
}

int tsdb_query(tsdb_t *db, uint32_t id, int64_t from_ms, int64_t to_ms, tsdb_point_cb cb,
               void *ctx) {
    if (id == 0 || id > db->nseries || from_ms > to_ms) return TSDB_EINVAL;
    tsdb_point *pts;
    size_t n;
    int rc = db_collect(db, id, from_ms, to_ms, 1, &pts, &n);
    for (size_t i = 0; i < n && rc == TSDB_OK; i++) rc = cb(pts[i].ts, pts[i].value, ctx);
    free(pts);
    return rc;
}
