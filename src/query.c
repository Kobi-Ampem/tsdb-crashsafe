#include <stdlib.h>

#include "db.h"

/* Each source (a segment, or memory) yields the series' points already sorted by timestamp
 * and without duplicates. A k-way merge combines them in one pass; when several sources hold
 * the same timestamp, the newest source wins (a segment's top WAL generation; memory is newest).
 * Sorting everything with qsort instead took 82% of a full-series query (docs/LOG.md). */
typedef struct {
    tsdb_point *p;
    size_t len, cap, pos;
    uint64_t age;
} source_t;

static int push(source_t *s, int64_t ts, double v) {
    if (s->len == s->cap) {
        size_t cap = s->cap ? s->cap * 2 : 1024;
        tsdb_point *g = realloc(s->p, cap * sizeof *g);
        if (!g) return -1;
        s->p = g;
        s->cap = cap;
    }
    s->p[s->len++] = (tsdb_point){ts, v};
    return 0;
}

int db_collect(tsdb_t *db, uint32_t id, int64_t from, int64_t to, int with_memory,
               tsdb_point **out, size_t *n) {
    static int64_t ts[SEG_BLOCK_POINTS];
    static double v[SEG_BLOCK_POINTS];
    *out = NULL;
    *n = 0;
    source_t *src = calloc(db->nsegs + 1, sizeof *src);
    if (!src) return TSDB_ENOMEM;
    uint32_t nsrc = 0;
    size_t total = 0;
    int rc = TSDB_OK;
    for (uint32_t s = 0; s < db->nsegs && rc == TSDB_OK; s++) {
        segment_t *seg = &db->segs[s];
        source_t *cur = &src[nsrc];
        cur->age = seg->gen_hi;
        /* A series' blocks are written in timestamp order, so they concatenate sorted. */
        for (uint32_t b = 0; b < seg->nblocks && rc == TSDB_OK; b++) {
            const seg_block *blk = &seg->blocks[b];
            if (blk->id != id || blk->max_ts < from || blk->min_ts > to) continue;
            if (segment_read_block(seg, b, ts, v) != 0) {
                rc = TSDB_EIO;
                break;
            }
            for (uint32_t k = 0; k < blk->count && rc == TSDB_OK; k++)
                if (ts[k] >= from && ts[k] <= to && push(cur, ts[k], v[k]) != 0) rc = TSDB_ENOMEM;
        }
        if (cur->len) {
            total += cur->len;
            nsrc++;
        }
    }
    if (with_memory && rc == TSDB_OK) {
        const memtable *m = &db->series[id - 1].mem;
        size_t lo = memtable_lower_bound(m, from), hi = lo;
        while (hi < m->len && m->pts[hi].ts <= to) hi++;
        if (hi > lo) {
            /* Borrow the memtable's points; not freed below (cap stays 0). */
            src[nsrc++] = (source_t){m->pts + lo, hi - lo, 0, 0, UINT64_MAX};
            total += hi - lo;
        }
    }
    tsdb_point *pts = NULL;
    if (rc == TSDB_OK && total) {
        pts = malloc(total * sizeof *pts);
        if (!pts) rc = TSDB_ENOMEM;
    }
    while (rc == TSDB_OK && total) {
        /* The smallest head timestamp; among equals, the newest source's value. */
        int best = -1;
        for (uint32_t i = 0; i < nsrc; i++) {
            if (src[i].pos == src[i].len) continue;
            if (best < 0) {
                best = (int)i;
                continue;
            }
            int64_t a = src[i].p[src[i].pos].ts, b = src[best].p[src[best].pos].ts;
            if (a < b || (a == b && src[i].age > src[best].age)) best = (int)i;
        }
        if (best < 0) break;
        tsdb_point head = src[best].p[src[best].pos];
        pts[(*n)++] = head;
        for (uint32_t i = 0; i < nsrc; i++)
            if (src[i].pos < src[i].len && src[i].p[src[i].pos].ts == head.ts) src[i].pos++;
    }
    for (uint32_t i = 0; i < nsrc; i++)
        if (src[i].cap) free(src[i].p);
    free(src);
    if (rc != TSDB_OK) {
        free(pts);
        *n = 0;
        return rc;
    }
    *out = pts;
    return TSDB_OK;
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
