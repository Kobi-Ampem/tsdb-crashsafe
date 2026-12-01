#define _DEFAULT_SOURCE
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "db.h"
#include "test.h"

static char dir[] = "/tmp/tsdb-flush-XXXXXX";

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
    int64_t prev;
    int ordered;
} acc_t;

static int add(int64_t ts, double v, void *ctx) {
    acc_t *a = ctx;
    a->ordered &= a->n == 0 || ts > a->prev;
    a->prev = ts;
    a->sum += v;
    a->n++;
    return 0;
}

int main(void) {
    CHECK(mkdtemp(dir) != NULL);
    tsdb_options opt = {.flush_points = 1000};
    tsdb_t *db = tsdb_open(dir, &opt);
    CHECK(db != NULL);
    uint32_t a, b;
    tsdb_series(db, "a", &a);
    tsdb_series(db, "b", &b);
    for (int i = 0; i < 2500; i++) CHECK(tsdb_write(db, (i % 2) ? b : a, i, 1.0) == TSDB_OK);
    CHECK(db->nsegs == 2 && db->mem_points == 500 && db->wal_gen == 3);
    CHECK(count_files("seg-") == 2 && count_files("wal-") == 1);

    /* Overwrite a point that now lives in the oldest segment: the newest write wins. */
    CHECK(tsdb_write(db, a, 10, 100.0) == TSDB_OK);
    acc_t acc = {.ordered = 1};
    CHECK(tsdb_query(db, a, 0, 3000, add, &acc) == TSDB_OK);
    CHECK(acc.n == 1250 && acc.ordered && acc.sum == 1249 + 100.0);
    CHECK(tsdb_close(db) == TSDB_OK);

    /* Reopen: segments plus the live WAL give the same answers. */
    db = tsdb_open(dir, &opt);
    CHECK(db != NULL && db->nsegs == 2 && db->nseries == 2);
    acc = (acc_t){.ordered = 1};
    CHECK(tsdb_query(db, a, 0, 3000, add, &acc) == TSDB_OK);
    CHECK(acc.n == 1250 && acc.ordered && acc.sum == 1249 + 100.0);
    acc = (acc_t){.ordered = 1};
    CHECK(tsdb_query(db, b, 100, 199, add, &acc) == TSDB_OK && acc.n == 50);
    /* A series created after the flushes keeps its id across reopen. */
    uint32_t c, c2;
    CHECK(tsdb_series(db, "c", &c) == TSDB_OK && c == 3);
    CHECK(tsdb_write(db, c, 1, 2.0) == TSDB_OK);
    CHECK(tsdb_close(db) == TSDB_OK);
    db = tsdb_open(dir, &opt);
    CHECK(db != NULL && tsdb_series(db, "c", &c2) == TSDB_OK && c2 == 3);

    /* Leftovers from a crash: a stale WAL already covered by a segment, and a temp file. */
    tsdb_io *io = tsdb_io_posix();
    char path[512];
    int fd;
    snprintf(path, sizeof path, "%s/wal-000001.log", dir);
    io->open(io, path, 1, &fd);
    io->close(io, fd);
    snprintf(path, sizeof path, "%s/flush.tmp", dir);
    io->open(io, path, 1, &fd);
    io->append(io, fd, "half", 4);
    io->close(io, fd);
    CHECK(tsdb_close(db) == TSDB_OK);
    db = tsdb_open(dir, &opt);
    CHECK(db != NULL);
    CHECK(count_files("wal-") == 1 && count_files("flush.tmp") == 0);
    CHECK(tsdb_close(db) == TSDB_OK);

    DIR *d = opendir(dir);
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        unlink(path);
    }
    closedir(d);
    rmdir(dir);
    return DONE();
}
