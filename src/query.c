#include "db.h"

int tsdb_query(tsdb_t *db, uint32_t id, int64_t from_ms, int64_t to_ms, tsdb_point_cb cb,
               void *ctx) {
    if (id == 0 || id > db->nseries || from_ms > to_ms) return TSDB_EINVAL;
    const memtable *m = &db->series[id - 1].mem;
    for (size_t i = memtable_lower_bound(m, from_ms); i < m->len && m->pts[i].ts <= to_ms; i++) {
        int rc = cb(m->pts[i].ts, m->pts[i].value, ctx);
        if (rc != 0) return rc;
    }
    return TSDB_OK;
}
