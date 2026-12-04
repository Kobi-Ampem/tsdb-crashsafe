/* bench_sqlite: the bench workload on SQLite, as the baseline.
 *
 * Table points(series INTEGER, ts INTEGER, value REAL, PRIMARY KEY(series, ts)) WITHOUT ROWID,
 * journal_mode=WAL, synchronous=FULL: each committed transaction is durable, the same promise
 * tsdb_sync makes. "Sync every 1,000 points" is one transaction per 1,000 rows.
 *
 *     bench_sqlite [--dir PATH] [--points N] [--series S]
 */
#define _DEFAULT_SOURCE
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "sqlite_api.h"

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static uint64_t rng = 0x853c49e6748fea9bull;  /* same generator and seed as bench.c */
static uint64_t next(void) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
}

static char path[4096], wal_path[4200], shm_path[4200];

static void remove_db(void) {
    unlink(path);
    unlink(wal_path);
    unlink(shm_path);
}

static sqlite3 *open_db(const char *sync) {
    sqlite3 *db;
    if (sqlite3_open(path, &db) != SQLITE_OK) exit(1);
    char sql[256];
    snprintf(sql, sizeof sql, "PRAGMA journal_mode=WAL; PRAGMA synchronous=%s;", sync);
    sqlite3_exec(db, sql, NULL, NULL, NULL);
    sqlite3_exec(db,
                 "CREATE TABLE IF NOT EXISTS points(series INTEGER, ts INTEGER, value REAL,"
                 " PRIMARY KEY(series, ts)) WITHOUT ROWID;",
                 NULL, NULL, NULL);
    return db;
}

static double ingest(const int64_t *ts, const double *v, uint64_t per_series, int nseries,
                     uint64_t batch, const char *sync) {
    remove_db();
    sqlite3 *db = open_db(sync);
    sqlite3_stmt *ins;
    sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO points VALUES (?, ?, ?)", -1, &ins, NULL);
    double t0 = now();
    uint64_t n = 0;
    if (batch) sqlite3_exec(db, "BEGIN", NULL, NULL, NULL);
    for (uint64_t i = 0; i < per_series; i++)
        for (int s = 0; s < nseries; s++) {
            sqlite3_bind_int64(ins, 1, s + 1);
            sqlite3_bind_int64(ins, 2, ts[i]);
            sqlite3_bind_double(ins, 3, v[i] + s);
            if (sqlite3_step(ins) != SQLITE_DONE) {
                fprintf(stderr, "insert: %s\n", sqlite3_errmsg(db));
                exit(1);
            }
            sqlite3_reset(ins);
            if (batch && ++n % batch == 0) {
                sqlite3_exec(db, "COMMIT", NULL, NULL, NULL);
                sqlite3_exec(db, "BEGIN", NULL, NULL, NULL);
            }
        }
    if (batch) sqlite3_exec(db, "COMMIT", NULL, NULL, NULL);
    sqlite3_finalize(ins);
    sqlite3_close(db);
    return (double)(per_series * (uint64_t)nseries) / (now() - t0);
}

static uint64_t file_size(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 ? (uint64_t)st.st_size : 0;
}

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

int main(int argc, char **argv) {
    const char *dir = "experiments/out/bench-sqlite";
    uint64_t points = 2000000;
    int nseries = 10;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--dir") && i + 1 < argc) dir = argv[++i];
        else if (!strcmp(argv[i], "--points") && i + 1 < argc) points = strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--series") && i + 1 < argc) nseries = atoi(argv[++i]);
    }
    mkdir("experiments/out", 0755);
    mkdir(dir, 0755);
    snprintf(path, sizeof path, "%s/points.db", dir);
    snprintf(wal_path, sizeof wal_path, "%s-wal", path);
    snprintf(shm_path, sizeof shm_path, "%s-shm", path);
    uint64_t per_series = points / (uint64_t)nseries;
    int64_t *ts = malloc(per_series * sizeof *ts);
    double *v = malloc(per_series * sizeof *v);
    double t = 24.0;
    for (uint64_t i = 0; i < per_series; i++) {
        ts[i] = 1700000000000 + (int64_t)i * 1000;
        if (next() % 10 == 0) t += next() % 2 ? 0.1 : -0.1;
        v[i] = round(t * 10) / 10;
    }
    printf("SQLite %s, %d series, %" PRIu64 " points, WAL mode, directory %s\n\n", sqlite3_libversion(), nseries,
           per_series * (uint64_t)nseries, dir);
    printf("| durability | points per second |\n|---|---|\n");
    printf("| commit every 1,000 points (synchronous=FULL) | %.0f |\n", ingest(ts, v, per_series, nseries, 1000, "FULL"));
    printf("| one transaction, synchronous=OFF | %.0f |\n", ingest(ts, v, per_series, nseries, per_series * (uint64_t)nseries, "OFF"));
    uint64_t small = 2000 / (uint64_t)nseries;
    printf("| commit every write (%" PRIu64 " points) | %.0f |\n", small * (uint64_t)nseries,
           ingest(ts, v, small, nseries, 0, "FULL"));

    ingest(ts, v, per_series, nseries, 1000, "FULL");
    sqlite3 *db = open_db("FULL");
    sqlite3_exec(db, "PRAGMA wal_checkpoint(TRUNCATE);", NULL, NULL, NULL);
    printf("\n| storage | bytes per point |\n|---|---|\n| database file after checkpoint | %.2f |\n",
           (double)file_size(path) / (double)(per_series * (uint64_t)nseries));

    enum { Q = 1000 };
    double lat[Q];
    sqlite3_stmt *q;
    sqlite3_prepare_v2(db, "SELECT ts, value FROM points WHERE series = ? AND ts BETWEEN ? AND ?", -1, &q, NULL);
    for (int k = 0; k < Q; k++) {
        int64_t start = ts[next() % (per_series - 3600)];
        double t0 = now();
        sqlite3_bind_int64(q, 1, 4);
        sqlite3_bind_int64(q, 2, start);
        sqlite3_bind_int64(q, 3, start + 3599 * 1000);
        uint64_t rows = 0;
        while (sqlite3_step(q) == SQLITE_ROW) rows++;
        sqlite3_reset(q);
        lat[k] = (now() - t0) * 1e6;
        if (rows != 3600) {
            fprintf(stderr, "query returned %" PRIu64 " rows, expected 3600\n", rows);
            return 1;
        }
    }
    qsort(lat, Q, sizeof *lat, cmp_double);
    double t0 = now();
    sqlite3_bind_int64(q, 1, 4);
    sqlite3_bind_int64(q, 2, INT64_MIN);
    sqlite3_bind_int64(q, 3, INT64_MAX);
    uint64_t all = 0;
    while (sqlite3_step(q) == SQLITE_ROW) all++;
    double scan = now() - t0;
    sqlite3_finalize(q);
    sqlite3_close(db);
    printf("\n| query | result |\n|---|---|\n");
    printf("| one hour of one series (3,600 points), median | %.0f us |\n| same, 99th percentile | %.0f us |\n",
           lat[Q / 2], lat[Q * 99 / 100]);
    printf("| full scan of one series (%" PRIu64 " points) | %.1f ms (%.1f M points/s) |\n", all, scan * 1e3,
           (double)all / scan / 1e6);
    remove_db();
    rmdir(dir);
    free(ts);
    free(v);
    return 0;
}
