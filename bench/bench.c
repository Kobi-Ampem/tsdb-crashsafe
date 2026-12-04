/* bench: ingest, storage, query and recovery benchmarks on the real filesystem.
 *
 * Workload: S series, one point per second each, values a random walk in 0.1 steps (like a
 * temperature sensor). Every test starts from an empty directory under the given path.
 *
 *     bench [--dir PATH] [--points N] [--series S]
 */
#define _DEFAULT_SOURCE
#include <dirent.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "db.h"
#include "tsdb.h"

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static void clear_dir(const char *dir) {
    DIR *d = opendir(dir);
    struct dirent *e;
    char p[4096];
    while (d && (e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        unlink(p);
    }
    if (d) closedir(d);
}

static uint64_t dir_bytes(const char *dir, const char *prefix) {
    DIR *d = opendir(dir);
    struct dirent *e;
    uint64_t total = 0;
    char p[4096];
    struct stat st;
    while (d && (e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.' || strncmp(e->d_name, prefix, strlen(prefix)) != 0) continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        if (stat(p, &st) == 0) total += (uint64_t)st.st_size;
    }
    if (d) closedir(d);
    return total;
}

typedef struct {
    int64_t *ts;
    double *v;
} workload;

static uint64_t rng = 0x853c49e6748fea9bull;
static uint64_t next(void) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
}

static workload make_workload(uint64_t points) {
    workload w = {malloc(points * sizeof(int64_t)), malloc(points * sizeof(double))};
    double t = 24.0;
    for (uint64_t i = 0; i < points; i++) {
        w.ts[i] = 1700000000000 + (int64_t)(i) * 1000;
        if (next() % 10 == 0) t += next() % 2 ? 0.1 : -0.1;
        w.v[i] = round(t * 10) / 10;
    }
    return w;
}

/* Writes points round-robin over the series (point i of series s at w[i]). Syncs every
 * sync_every points (0: only at close). Returns points per second. */
static double ingest(const char *dir, const workload *w, uint64_t per_series, int nseries,
                     uint64_t sync_every, tsdb_sync_mode mode, uint32_t flush_points) {
    clear_dir(dir);
    tsdb_options opt = {.sync_mode = mode, .flush_points = flush_points};
    tsdb_t *db = tsdb_open(dir, &opt);
    uint32_t ids[64];
    char name[32];
    for (int s = 0; s < nseries; s++) {
        snprintf(name, sizeof name, "node%02d.temp_c", s);
        tsdb_series(db, name, &ids[s]);
    }
    double t0 = now();
    uint64_t n = 0;
    for (uint64_t i = 0; i < per_series; i++)
        for (int s = 0; s < nseries; s++) {
            if (tsdb_write(db, ids[s], w->ts[i], w->v[i] + s) != TSDB_OK) return -1;
            if (sync_every && ++n % sync_every == 0 && tsdb_sync(db) != TSDB_OK) return -1;
        }
    if (tsdb_close(db) != TSDB_OK) return -1;
    return (double)(per_series * (uint64_t)nseries) / (now() - t0);
}

static int count_cb(int64_t ts, double v, void *ctx) {
    (void)ts, (void)v;
    (*(uint64_t *)ctx)++;
    return 0;
}

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

int main(int argc, char **argv) {
    const char *dir = "experiments/out/bench-data";
    uint64_t points = 2000000;
    int nseries = 10;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--dir") && i + 1 < argc) dir = argv[++i];
        else if (!strcmp(argv[i], "--points") && i + 1 < argc) points = strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--series") && i + 1 < argc) nseries = atoi(argv[++i]);
    }
    mkdir("experiments/out", 0755);
    mkdir(dir, 0755);
    uint64_t per_series = points / (uint64_t)nseries;
    workload w = make_workload(per_series);
    printf("tsdb-crashsafe %s, %d series, %" PRIu64 " points, directory %s\n\n", tsdb_version(), nseries,
           per_series * (uint64_t)nseries, dir);

    /* 1. Ingest under three durability policies. */
    printf("| durability | points per second |\n|---|---|\n");
    printf("| sync every 1,000 points | %.0f |\n", ingest(dir, &w, per_series, nseries, 1000, TSDB_SYNC_MANUAL, 0));
    printf("| sync only at close | %.0f |\n", ingest(dir, &w, per_series, nseries, 0, TSDB_SYNC_MANUAL, 0));
    uint64_t small = 2000 / (uint64_t)nseries;
    printf("| sync every write (%" PRIu64 " points) | %.0f |\n", small * (uint64_t)nseries,
           ingest(dir, &w, small, nseries, 0, TSDB_SYNC_EVERY_WRITE, 0));

    /* 2. Storage: everything in the WAL (flushing off), then segments after a flush and a
     * compaction. */
    ingest(dir, &w, per_series, nseries, 1000, TSDB_SYNC_MANUAL, UINT32_MAX);
    tsdb_options big_mem = {.flush_points = UINT32_MAX};
    tsdb_t *db = tsdb_open(dir, &big_mem);
    double wal_bpp = (double)dir_bytes(dir, "wal-") / (double)(per_series * (uint64_t)nseries);
    db_flush(db);
    tsdb_compact(db);
    double seg_bpp = (double)dir_bytes(dir, "seg-") / (double)(per_series * (uint64_t)nseries);
    printf("\n| storage | bytes per point |\n|---|---|\n| raw (8-byte timestamp + 8-byte value) | 16.00 |\n");
    printf("| write-ahead log | %.2f |\n| compacted segment | %.2f |\n", wal_bpp, seg_bpp);

    /* 3. Queries on the compacted data: 1,000 random one-hour ranges of one series, and a
     * full scan of one series. */
    enum { Q = 1000 };
    double lat[Q];
    uint32_t id;
    tsdb_series(db, "node03.temp_c", &id);
    for (int q = 0; q < Q; q++) {
        int64_t start = w.ts[next() % (per_series - 3600)];
        uint64_t n = 0;
        double t0 = now();
        tsdb_query(db, id, start, start + 3599 * 1000, count_cb, &n);
        lat[q] = (now() - t0) * 1e6;
        if (n != 3600) {
            fprintf(stderr, "query returned %" PRIu64 " points, expected 3600\n", n);
            return 1;
        }
    }
    qsort(lat, Q, sizeof *lat, cmp_double);
    uint64_t all = 0;
    double t0 = now();
    tsdb_query(db, id, INT64_MIN, INT64_MAX, count_cb, &all);
    double scan = now() - t0;
    printf("\n| query (compacted) | result |\n|---|---|\n");
    printf("| one hour of one series (3,600 points), median | %.0f us |\n| same, 99th percentile | %.0f us |\n",
           lat[Q / 2], lat[Q * 99 / 100]);
    printf("| full scan of one series (%" PRIu64 " points) | %.1f ms (%.1f M points/s) |\n", all, scan * 1e3,
           (double)all / scan / 1e6);
    tsdb_close(db);

    /* 4. Recovery time against WAL size (no flush, so everything is replayed). */
    printf("\n| WAL size | points replayed | open time |\n|---|---|---|\n");
    uint64_t sizes[] = {1, 16, 64};
    for (int k = 0; k < 3; k++) {
        uint64_t n = sizes[k] * 1000000 / 29;  /* 29 bytes per point record */
        workload big = make_workload(n);
        ingest(dir, &big, n, 1, 100000, TSDB_SYNC_MANUAL, UINT32_MAX);
        t0 = now();
        db = tsdb_open(dir, NULL);
        double open_s = now() - t0;
        printf("| %.1f MB | %" PRIu64 " | %.0f ms |\n", (double)dir_bytes(dir, "wal-") / 1e6, db->mem_points,
               open_s * 1e3);
        tsdb_close(db);
        free(big.ts);
        free(big.v);
    }
    clear_dir(dir);
    rmdir(dir);
    free(w.ts);
    free(w.v);
    return 0;
}
