#define _DEFAULT_SOURCE
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "db.h"
#include "test.h"

static char dir[] = "/tmp/tsdb-compact-XXXXXX";

static int count_files(const char *prefix) {
    DIR *d = opendir(dir);
    struct dirent *e;
    int n = 0;
    while ((e = readdir(d)) != NULL) n += strncmp(e->d_name, prefix, strlen(prefix)) == 0;
    closedir(d);
    return n;
}

typedef struct {
    int n;
    double sum;
} acc_t;

static int add(int64_t ts, double v, void *ctx) {
    (void)ts;
    acc_t *a = ctx;
    a->n++;
    a->sum += v;
    return 0;
}

int main(void) {
    CHECK(mkdtemp(dir) != NULL);
    tsdb_options opt = {.flush_points = 100, .max_segments = 1000};  /* no automatic compaction */
    tsdb_t *db = tsdb_open(dir, &opt);
    uint32_t a, b;
    tsdb_series(db, "a", &a);
    tsdb_series(db, "b", &b);
    for (int i = 0; i < 1000; i++) tsdb_write(db, (i % 2) ? b : a, i / 2, 1.0);
    /* Overwrites spread over several segments: the newest must survive compaction. */
    for (int i = 0; i < 200; i++) tsdb_write(db, a, i, 2.0);
    for (int i = 0; i < 100; i++) tsdb_write(db, a, i, 3.0);
    CHECK(db->nsegs == 13 && count_files("seg-") == 13);

    acc_t before = {0}, after = {0};
    tsdb_query(db, a, 0, 1000, add, &before);
    CHECK(tsdb_compact(db) == TSDB_OK);
    CHECK(db->nsegs == 1 && count_files("seg-") == 1 && count_files("compact.tmp") == 0);
    CHECK(db->segs[0].gen_lo == 1 && db->segs[0].gen_hi == 13);
    tsdb_query(db, a, 0, 1000, add, &after);
    CHECK(before.n == 500 && after.n == 500);
    CHECK(after.sum == before.sum && after.sum == 100 * 3.0 + 100 * 2.0 + 300 * 1.0);
    CHECK(tsdb_close(db) == TSDB_OK);

    db = tsdb_open(dir, &opt);
    acc_t reopened = {0};
    tsdb_query(db, a, 0, 1000, add, &reopened);
    CHECK(reopened.n == 500 && reopened.sum == after.sum);
    CHECK(tsdb_compact(db) == TSDB_OK);  /* one segment: nothing to do */
    CHECK(tsdb_close(db) == TSDB_OK);

    /* Automatic compaction once flushes pass max_segments. */
    tsdb_options autoopt = {.flush_points = 100, .max_segments = 4};
    db = tsdb_open(dir, &autoopt);
    tsdb_series(db, "a", &a);
    for (int i = 0; i < 1000; i++) tsdb_write(db, a, 10000 + i, 5.0);
    CHECK(db->nsegs <= 5);
    acc_t all = {0};
    tsdb_query(db, a, 0, 100000, add, &all);
    CHECK(all.n == 1500);
    CHECK(tsdb_close(db) == TSDB_OK);

    /* A crash after the merged segment was written but before the old ones were deleted:
     * recovery removes the covered ones. Simulate by restoring an old segment file. */
    db = tsdb_open(dir, &opt);
    CHECK(tsdb_close(db) == TSDB_OK);
    char p[512];
    tsdb_io *io = tsdb_io_posix();
    int fd;
    snprintf(p, sizeof p, "%s/seg-000002-000002.tsd", dir);
    io->open(io, p, 1, &fd);  /* contents do not matter: it is covered, so it is never read */
    io->close(io, fd);
    db = tsdb_open(dir, &opt);
    CHECK(db != NULL && access(p, F_OK) != 0);
    acc_t again = {0};
    tsdb_query(db, a, 0, 100000, add, &again);
    CHECK(again.n == 1500);
    CHECK(tsdb_close(db) == TSDB_OK);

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
