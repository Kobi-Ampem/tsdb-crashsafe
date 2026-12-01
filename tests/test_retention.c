#define _DEFAULT_SOURCE
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "db.h"
#include "test.h"

typedef struct {
    int n;
    int64_t first;
} acc_t;

static int add(int64_t ts, double v, void *ctx) {
    (void)v;
    acc_t *a = ctx;
    if (a->n++ == 0) a->first = ts;
    return 0;
}

int main(void) {
    char dir[] = "/tmp/tsdb-ret-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    /* One point a second for 2,000 s; keep the last 500 s. */
    tsdb_options opt = {.flush_points = 300, .max_segments = 1000, .retention_ms = 500000};
    tsdb_t *db = tsdb_open(dir, &opt);
    uint32_t id;
    tsdb_series(db, "temp", &id);
    for (int i = 0; i < 2000; i++) tsdb_write(db, id, (int64_t)i * 1000, 20.0);
    CHECK(db->nsegs == 6 && db->mem_points == 200);

    acc_t a = {0};
    tsdb_query(db, id, INT64_MIN, INT64_MAX, add, &a);
    CHECK(a.n == 2000);  /* queries never filter: only compaction drops data */
    CHECK(tsdb_compact(db) == TSDB_OK);
    a = (acc_t){0};
    tsdb_query(db, id, INT64_MIN, INT64_MAX, add, &a);
    /* Newest point is 1,999,000 ms; cutoff 1,499,000. Segments keep 1,499..1,799 s; memory
     * still holds 1,800..1,999 s, which the next flush and compaction will handle. */
    CHECK(a.first == 1499000);
    CHECK(a.n == 501);
    CHECK(tsdb_close(db) == TSDB_OK);

    /* Reopen: the trimmed data stays trimmed. A lone segment is trimmed too. */
    db = tsdb_open(dir, &opt);
    a = (acc_t){0};
    tsdb_query(db, id, INT64_MIN, INT64_MAX, add, &a);
    CHECK(a.n == 501 && a.first == 1499000);
    for (int i = 2000; i < 2400; i++) tsdb_write(db, id, (int64_t)i * 1000, 20.0);
    CHECK(tsdb_compact(db) == TSDB_OK && db->nsegs == 1);
    a = (acc_t){0};
    tsdb_query(db, id, INT64_MIN, INT64_MAX, add, &a);
    /* Two more flushes put everything in segments; newest 2,399,000, so cutoff 1,899,000. */
    CHECK(db->mem_points == 0);
    CHECK(a.first == 1899000 && a.n == 501);
    CHECK(tsdb_close(db) == TSDB_OK);

    char p[512];
    DIR *d = opendir(dir);
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        unlink(p);
    }
    closedir(d);
    rmdir(dir);
    return DONE();
}
