#include "memtable.h"
#include "test.h"

int main(void) {
    memtable m = {0};
    for (int i = 0; i < 1000; i++) CHECK(memtable_put(&m, i * 10, i) == 0);
    CHECK(m.len == 1000);
    /* Late point goes in its place. */
    CHECK(memtable_put(&m, 15, -1.5) == 0);
    CHECK(m.len == 1001 && m.pts[2].ts == 15 && m.pts[2].value == -1.5 && m.pts[3].ts == 20);
    /* Same timestamp: last write wins, no duplicate. */
    CHECK(memtable_put(&m, 20, 99.0) == 0);
    CHECK(memtable_put(&m, 9990, 7.0) == 0);
    CHECK(m.len == 1001 && m.pts[3].value == 99.0 && m.pts[1000].value == 7.0);
    int sorted = 1;
    for (size_t i = 1; i < m.len; i++) sorted &= m.pts[i - 1].ts < m.pts[i].ts;
    CHECK(sorted);
    CHECK(memtable_lower_bound(&m, 16) == 3);
    CHECK(memtable_lower_bound(&m, -5) == 0);
    CHECK(memtable_lower_bound(&m, 100000) == m.len);
    memtable_free(&m);
    return DONE();
}
