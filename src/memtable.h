#ifndef TSDB_MEMTABLE_H
#define TSDB_MEMTABLE_H

#include <stddef.h>
#include <stdint.h>

/* Points of one series held in memory, always sorted by timestamp with no duplicates: an
 * insert with an existing timestamp replaces the value (last write wins). In-order appends,
 * the normal case for sensors, cost O(1); a late point is placed by binary search. */
typedef struct {
    int64_t ts;
    double value;
} tsdb_point;

typedef struct {
    tsdb_point *pts;
    size_t len, cap;
} memtable;

int memtable_put(memtable *m, int64_t ts, double value);
void memtable_free(memtable *m);

/* Index of the first point with ts >= t. */
size_t memtable_lower_bound(const memtable *m, int64_t t);

#endif
