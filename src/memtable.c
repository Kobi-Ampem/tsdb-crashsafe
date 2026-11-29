#include <stdlib.h>
#include <string.h>

#include "memtable.h"

size_t memtable_lower_bound(const memtable *m, int64_t t) {
    size_t lo = 0, hi = m->len;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (m->pts[mid].ts < t) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

int memtable_put(memtable *m, int64_t ts, double value) {
    size_t at = m->len;
    if (m->len > 0 && ts <= m->pts[m->len - 1].ts) {
        at = memtable_lower_bound(m, ts);
        if (at < m->len && m->pts[at].ts == ts) {
            m->pts[at].value = value;
            return 0;
        }
    }
    if (m->len == m->cap) {
        size_t cap = m->cap ? m->cap * 2 : 64;
        tsdb_point *p = realloc(m->pts, cap * sizeof *p);
        if (!p) return -1;
        m->pts = p;
        m->cap = cap;
    }
    memmove(m->pts + at + 1, m->pts + at, (m->len - at) * sizeof *m->pts);
    m->pts[at] = (tsdb_point){ts, value};
    m->len++;
    return 0;
}

void memtable_free(memtable *m) {
    free(m->pts);
    memset(m, 0, sizeof *m);
}
