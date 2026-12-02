/* crashtest: random workloads, cut by a simulated power cut, then checked.
 *
 * Each trial runs a random workload against faultfs once to count its I/O operations, then
 * again with the power cut at a random one of them. The surviving disk state is written to a
 * real directory and opened with the normal POSIX backend, and every point is checked:
 *   - every acknowledged point is present, with its acknowledged value or a later one;
 *   - every point present was really written to that series and timestamp;
 *   - the recovered database accepts writes and reopens.
 * Values are write sequence numbers, so each surviving value identifies exactly one write.
 *
 * --plant <bug> wraps faultfs so the engine behaves as if it had a known durability bug, to show
 * the trials catch it: skip-sync (file syncs do nothing), skip-dir-sync (directory syncs do
 * nothing), skip-truncate (a torn WAL tail is left in place).
 *
 *     crashtest [--trials N] [--seed S] [--plant BUG] [--verbose]
 */
#define _DEFAULT_SOURCE
#include <dirent.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "db.h"
#include "faultfs.h"
#include "tsdb.h"

#define NSERIES 4
#define TS_SPAN 4096
#define MAX_WRITES 4096

static const char *names[NSERIES] = {"node01.temp_c", "node01.humidity_pct", "node01.tank_level_mm",
                                     "node01.state"};

typedef struct {
    uint32_t acked[NSERIES][TS_SPAN];   /* write number of the acknowledged version, 0 if none */
    uint32_t latest[NSERIES][TS_SPAN];  /* write number of the latest version */
    uint8_t seq_series[MAX_WRITES + 1];
    uint16_t seq_ts[MAX_WRITES + 1];
    uint32_t nseq;
    uint32_t dirty[MAX_WRITES];         /* keys written since the last acknowledgement */
    uint32_t ndirty;
    uint32_t acked_points;
} model_t;

typedef struct {
    uint64_t trials, failures, acked_points, torn_tails, with_segments, compacted, tmp_left, covered_left;
} stats_t;

/* Planted bugs: an I/O table that forwards to faultfs except for one operation. */
static tsdb_io planted;
static tsdb_io *inner;
static const char *plant;

static int noop_sync(tsdb_io *io, int fd) { (void)io, (void)fd; return 0; }
static int noop_sync_dir(tsdb_io *io, const char *dir) { (void)io, (void)dir; return 0; }
static int noop_truncate(tsdb_io *io, int fd, uint64_t len) { (void)io, (void)fd, (void)len; return 0; }

#define FWD(name, ret, params, args) \
    static ret fwd_##name params { (void)io; return inner->name args; }
FWD(mkdir, int, (tsdb_io *io, const char *p), (inner, p))
FWD(open, int, (tsdb_io *io, const char *p, int c, int *fd), (inner, p, c, fd))
FWD(read, int64_t, (tsdb_io *io, int fd, void *b, size_t n, uint64_t o), (inner, fd, b, n, o))
FWD(size, int, (tsdb_io *io, int fd, uint64_t *sz), (inner, fd, sz))
FWD(append, int, (tsdb_io *io, int fd, const void *b, size_t n), (inner, fd, b, n))
FWD(truncate, int, (tsdb_io *io, int fd, uint64_t n), (inner, fd, n))
FWD(sync, int, (tsdb_io *io, int fd), (inner, fd))
FWD(close, int, (tsdb_io *io, int fd), (inner, fd))
FWD(rename, int, (tsdb_io *io, const char *a, const char *b), (inner, a, b))
FWD(unlink, int, (tsdb_io *io, const char *p), (inner, p))
FWD(sync_dir, int, (tsdb_io *io, const char *d), (inner, d))
FWD(list, int, (tsdb_io *io, const char *d, tsdb_list_cb cb, void *arg), (inner, d, cb, arg))

static tsdb_io *with_plant(tsdb_io *io) {
    if (!plant) return io;
    inner = io;
    planted = (tsdb_io){NULL, fwd_mkdir, fwd_open, fwd_read, fwd_size, fwd_append, fwd_truncate,
                        fwd_sync, fwd_close, fwd_rename, fwd_unlink, fwd_sync_dir, fwd_list};
    if (!strcmp(plant, "skip-sync")) planted.sync = noop_sync;
    else if (!strcmp(plant, "skip-dir-sync")) planted.sync_dir = noop_sync_dir;
    else if (!strcmp(plant, "skip-truncate")) planted.truncate = noop_truncate;
    return &planted;
}

static uint64_t rng_next(uint64_t *s) {
    *s ^= *s >> 12;
    *s ^= *s << 25;
    *s ^= *s >> 27;
    return *s * 2685821657736338717ull;
}

static void ack(model_t *m) {
    for (uint32_t i = 0; i < m->ndirty; i++) {
        uint32_t s = m->dirty[i] / TS_SPAN, ts = m->dirty[i] % TS_SPAN;
        if (m->acked[s][ts] == 0) m->acked_points++;
        m->acked[s][ts] = m->latest[s][ts];
    }
    m->ndirty = 0;
}

/* Runs the workload for this seed. Returns 0 if it ended normally or because the power went;
 * 1 if the engine failed while the power was still on (a bug). */
static int workload(uint64_t seed, tsdb_io *io, faultfs *fs, model_t *m, const char **why) {
    uint64_t r = seed * 0x9E3779B97F4A7C15ull + 1;
    tsdb_options opt = {.sync_mode = rng_next(&r) % 4 == 0 ? TSDB_SYNC_EVERY_WRITE : TSDB_SYNC_MANUAL,
                        .io = io};
    /* Half the trials flush to segments often and compact after 2 to 4 segments, so power
     * cuts land inside flushes and compactions too. */
    if (rng_next(&r) % 2) {
        opt.flush_points = 50 + (uint32_t)(rng_next(&r) % 400);
        opt.max_segments = 2 + (uint32_t)(rng_next(&r) % 3);
    }
    int steps = 200 + (int)(rng_next(&r) % 1800);
    uint32_t ids[NSERIES] = {0};
    int64_t t[NSERIES] = {0};
    tsdb_t *db = tsdb_open("/db", &opt);
    if (!db) return faultfs_powered(fs) ? (*why = "open failed with power on", 1) : 0;
    int rc = TSDB_OK;
    for (int step = 0; step < steps; step++) {
        uint64_t roll = rng_next(&r) % 1000;
        if (roll < 40) {
            if ((rc = tsdb_sync(db)) == TSDB_OK) ack(m);
        } else if (roll < 42) {
            rc = tsdb_compact(db);  /* acknowledges nothing by itself */
        } else if (roll < 45) {
            rc = tsdb_close(db);
            db = NULL;
            if (rc == TSDB_OK) ack(m);
            else break;
            memset(ids, 0, sizeof ids);
            db = tsdb_open("/db", &opt);
            if (!db) return faultfs_powered(fs) ? (*why = "reopen failed with power on", 1) : 0;
        } else {
            int s = (int)(rng_next(&r) % NSERIES);
            if (!ids[s] && (rc = tsdb_series(db, names[s], &ids[s])) != TSDB_OK) break;
            int64_t ts;
            if (rng_next(&r) % 100 < 3) ts = (int64_t)(rng_next(&r) % (uint64_t)(t[s] + 1));
            else ts = t[s] += 1 + (int64_t)(rng_next(&r) % 3);
            if (ts >= TS_SPAN) continue;
            uint32_t seq = ++m->nseq;
            m->seq_series[seq] = (uint8_t)s;
            m->seq_ts[seq] = (uint16_t)ts;
            m->latest[s][ts] = seq;
            m->dirty[m->ndirty++] = (uint32_t)s * TS_SPAN + (uint32_t)ts;
            if ((rc = tsdb_write(db, ids[s], ts, (double)seq)) != TSDB_OK) break;
            if (opt.sync_mode == TSDB_SYNC_EVERY_WRITE) ack(m);
        }
        if (rc != TSDB_OK) break;
    }
    if (db) {
        int close_rc = tsdb_close(db);
        if (rc == TSDB_OK && close_rc == TSDB_OK) ack(m);
        if (rc == TSDB_OK) rc = close_rc;
    }
    if (rc != TSDB_OK && faultfs_powered(fs)) return (*why = "error with power on", 1);
    return 0;
}

typedef struct {
    const model_t *m;
    int s;
    uint8_t *found;
    const char *why;
} check_t;

static int check_point(int64_t ts, double v, void *ctx) {
    check_t *c = ctx;
    uint32_t seq = (uint32_t)v;
    if ((double)seq != v || seq == 0 || seq > c->m->nseq) return (c->why = "value never written", 1);
    if (c->m->seq_series[seq] != c->s || c->m->seq_ts[seq] != ts) return (c->why = "value from another key", 1);
    if (seq < c->m->acked[c->s][ts]) return (c->why = "older than the acknowledged value", 1);
    c->found[ts] = 1;
    return 0;
}

static int after_point(int64_t ts, double v, void *ctx) {
    check_t *c = ctx;
    if (ts == 1 && v == 1.0) c->found[1] = 1;
    return 0;
}

static void clear_dir(const char *dir) {
    DIR *d = opendir(dir);
    struct dirent *e;
    char p[512];
    while (d && (e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        unlink(p);
    }
    if (d) closedir(d);
}

/* One trial. Returns 0 if it passed. */
static int trial(uint64_t seed, const char *out, stats_t *st, int verbose) {
    static model_t m;
    const char *why = NULL;

    /* Dry run: count the operations. */
    memset(&m, 0, sizeof m);
    faultfs *fs = faultfs_new();
    if (workload(seed, with_plant(faultfs_io(fs)), fs, &m, &why)) goto bug;
    uint64_t total = faultfs_ops(fs);
    faultfs_free(fs);

    /* Real run with the power cut at a random operation. */
    uint64_t r = seed ^ 0xC0FFEEull;
    uint64_t cut = 1 + rng_next(&r) % total;
    memset(&m, 0, sizeof m);
    fs = faultfs_new();
    faultfs_cut_power_after(fs, cut);
    if (workload(seed, with_plant(faultfs_io(fs)), fs, &m, &why)) goto bug;

    clear_dir(out);
    if (faultfs_materialize(fs, "/db", out, seed) != 0) { why = "materialize failed"; goto bug; }
    faultfs_free(fs);
    fs = NULL;

    /* Recovery itself runs on the real filesystem; a planted bug applies there too. */
    tsdb_options ropt = {.io = with_plant(tsdb_io_posix())};
    tsdb_t *db = tsdb_open(out, &ropt);
    if (!db) { why = "recovery failed to open"; goto bug; }
    if (db->recovered_dropped) st->torn_tails++;
    if (db->nsegs) st->with_segments++;
    for (uint32_t i = 0; i < db->nsegs; i++)
        if (db->segs[i].gen_lo < db->segs[i].gen_hi) {
            st->compacted++;
            break;
        }
    if (db->recovered_tmps) st->tmp_left++;          /* the power went mid-flush or mid-compaction */
    if (db->recovered_covered) st->covered_left++;   /* the power went while deleting merged segments */
    static uint8_t found[TS_SPAN];
    for (int s = 0; s < NSERIES; s++) {
        uint32_t id;
        if (tsdb_series(db, names[s], &id) != TSDB_OK) { why = "series lookup failed"; break; }
        memset(found, 0, sizeof found);
        check_t c = {&m, s, found, NULL};
        if (tsdb_query(db, id, 0, TS_SPAN, check_point, &c) != TSDB_OK) { why = c.why; break; }
        for (int ts = 0; ts < TS_SPAN; ts++)
            if (m.acked[s][ts] && !found[ts]) { why = "acknowledged point missing"; break; }
        if (why) break;
    }
    if (!why) {
        uint32_t id;
        if (tsdb_series(db, "after.recovery", &id) != TSDB_OK || tsdb_write(db, id, 1, 1.0) != TSDB_OK)
            why = "recovered database rejects writes";
    }
    if (tsdb_close(db) != TSDB_OK && !why) why = "close after recovery failed";
    /* The point written after recovery must survive a reopen: new records must not land
     * behind a damaged tail that the next recovery would stop at. */
    if (!why) {
        db = tsdb_open(out, &ropt);
        if (!db) {
            why = "second reopen failed";
        } else {
            uint32_t id;
            uint8_t seen[2] = {0};
            check_t c = {&m, -1, seen, NULL};
            if (tsdb_series(db, "after.recovery", &id) != TSDB_OK ||
                tsdb_query(db, id, 1, 1, after_point, &c) != TSDB_OK || !seen[1])
                why = "write after recovery lost on reopen";
            tsdb_close(db);
        }
    }
    if (why) goto bug;
    st->acked_points += m.acked_points;
    if (verbose) printf("seed %" PRIu64 ": ok, cut at op %" PRIu64 " of %" PRIu64 ", %u acked points\n",
                        seed, cut, total, m.acked_points);
    return 0;
bug:
    if (fs) faultfs_free(fs);
    printf("FAIL seed %" PRIu64 ": %s\n", seed, why ? why : "?");
    st->failures++;
    return 1;
}

int main(int argc, char **argv) {
    uint64_t trials = 1000, seed0 = 1;
    int verbose = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--trials") && i + 1 < argc) trials = strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--seed") && i + 1 < argc) seed0 = strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--plant") && i + 1 < argc) plant = argv[++i];
        else if (!strcmp(argv[i], "--verbose")) verbose = 1;
        else {
            fprintf(stderr, "usage: crashtest [--trials N] [--seed S] [--plant BUG] [--verbose]\n");
            return 2;
        }
    }
    char out[] = "/tmp/tsdb-crash-XXXXXX";
    if (!mkdtemp(out)) return 2;
    stats_t st = {0};
    for (uint64_t i = 0; i < trials; i++, st.trials++) trial(seed0 + i, out, &st, verbose);
    clear_dir(out);
    rmdir(out);
    if (plant) printf("planted bug: %s\n", plant);
    printf("crashtest: %" PRIu64 " trials from seed %" PRIu64 ", %" PRIu64 " failed; %" PRIu64
           " acknowledged points checked; torn WAL tail cut in %" PRIu64 " trials; segments recovered in %"
           PRIu64 "\n",
           st.trials, seed0, st.failures, st.acked_points, st.torn_tails, st.with_segments);
    printf("recovery found: a compacted segment in %" PRIu64 " trials, a half-written segment file in %" PRIu64
           ", segments left behind by a compaction in %" PRIu64 "\n",
           st.compacted, st.tmp_left, st.covered_left);
    return st.failures != 0;
}
