#define _DEFAULT_SOURCE
#include <stdlib.h>
#include <unistd.h>

#include "test.h"
#include "tsdb.h"

typedef struct {
    int n;
    int64_t first, last;
    double sum;
    int stop_after;
} acc_t;

static int add(int64_t ts, double v, void *ctx) {
    acc_t *a = ctx;
    if (a->n == 0) a->first = ts;
    a->last = ts;
    a->sum += v;
    a->n++;
    return (a->stop_after && a->n == a->stop_after) ? 42 : 0;
}

int main(void) {
    char dir[] = "/tmp/tsdb-q-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    tsdb_t *db = tsdb_open(dir, NULL);
    uint32_t id, other;
    CHECK(tsdb_series(db, "a", &id) == TSDB_OK);
    CHECK(tsdb_series(db, "b", &other) == TSDB_OK);
    for (int i = 0; i < 100; i++) tsdb_write(db, id, i * 10, 1.0);
    tsdb_write(db, other, 50, 1000.0);

    acc_t a = {0};
    CHECK(tsdb_query(db, id, 100, 200, add, &a) == TSDB_OK);
    CHECK(a.n == 11 && a.first == 100 && a.last == 200 && a.sum == 11.0);  /* both ends included */

    a = (acc_t){0};
    CHECK(tsdb_query(db, id, 101, 109, add, &a) == TSDB_OK && a.n == 0);  /* between points */
    a = (acc_t){0};
    CHECK(tsdb_query(db, id, -1000, 1000000, add, &a) == TSDB_OK && a.n == 100);
    a = (acc_t){.stop_after = 3};
    CHECK(tsdb_query(db, id, 0, 990, add, &a) == 42 && a.n == 3);       /* early stop */
    CHECK(tsdb_query(db, id, 10, 0, add, &a) == TSDB_EINVAL);
    CHECK(tsdb_query(db, 9, 0, 10, add, &a) == TSDB_EINVAL);
    a = (acc_t){0};
    CHECK(tsdb_query(db, other, 0, 990, add, &a) == TSDB_OK && a.n == 1 && a.sum == 1000.0);

    tsdb_close(db);
    char path[512];
    snprintf(path, sizeof path, "%s/wal-000001.log", dir);
    unlink(path);
    rmdir(dir);
    return DONE();
}
