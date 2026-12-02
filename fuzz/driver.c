/* A stand-in for libFuzzer where clang is not available: builds valid seed inputs (a real WAL
 * and a real segment), then feeds the target mutated copies of them and of earlier inputs.
 * Not coverage-guided, so weaker than libFuzzer; CI runs libFuzzer itself.
 *
 *     fuzz_<target> [--runs N] [--seed S] [--write-seeds DIR]
 */
#define _DEFAULT_SOURCE
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "faultfs.h"
#include "segment.h"
#include "tsdb.h"

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);
void fuzz_report(void);
int fuzz_seed_kind(void);
int fuzz_last_accepted(void);

static uint64_t rng;
static uint64_t next(void) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
}

typedef struct {
    uint8_t *p;
    size_t n;
} blob;

/* Reads a whole file out of faultfs. */
static blob slurp(faultfs *fs, const char *path) {
    tsdb_io *io = faultfs_io(fs);
    int fd;
    blob b = {0};
    uint64_t size;
    if (io->open(io, path, 0, &fd) != 0) return b;
    io->size(io, fd, &size);
    b.p = malloc(size ? size : 1);
    b.n = (size_t)io->read(io, fd, b.p, size, 0);
    io->close(io, fd);
    return b;
}

static void make_seeds(blob *wal, blob *seg) {
    faultfs *fs = faultfs_new();
    tsdb_options opt = {.io = faultfs_io(fs), .flush_points = 1u << 30};
    tsdb_t *db = tsdb_open("/db", &opt);
    uint32_t a, b;
    tsdb_series(db, "node01.temp_c", &a);
    tsdb_series(db, "node01.state", &b);
    for (int i = 0; i < 200; i++) {
        tsdb_write(db, a, 1700000000000 + i * 1000, 20 + i * 0.1);
        if (i % 7 == 0) tsdb_write(db, b, 1700000000000 + i * 1000, i % 3);
    }
    tsdb_close(db);
    *wal = slurp(fs, "/db/wal-000001.log");
    faultfs_free(fs);

    fs = faultfs_new();
    tsdb_point pts[300];
    for (int i = 0; i < 300; i++) pts[i] = (tsdb_point){i * 1000 + (i % 5), 20 + (i % 17) * 0.25};
    seg_input in[] = {{1, "node01.temp_c", pts, 300}, {2, "node01.state", pts, 10}};
    segment_write(faultfs_io(fs), "/db", "/db/x.tmp", "/db/s.tsd", 1, 1, in, 2);
    *seg = slurp(fs, "/db/s.tsd");
    faultfs_free(fs);
}

/* Half the mutants only change bytes in place (kinds 0, 1, 3): length-changing edits shift
 * every offset in a segment's index, so almost all of them fail the structural checks before
 * reaching the deeper parsing. */
static void mutate(blob *b) {
    int edits = 1 + (int)(next() % 8);
    int in_place = next() % 2;
    static const int in_place_kinds[] = {0, 1, 3};
    for (int e = 0; e < edits; e++) {
        size_t at = b->n ? (size_t)(next() % b->n) : 0;
        int kind = in_place ? in_place_kinds[next() % 3] : (int)(next() % 6);
        switch (kind) {
        case 0: if (b->n) b->p[at] ^= (uint8_t)(1u << (next() % 8)); break;          /* flip a bit */
        case 1: if (b->n) b->p[at] = (uint8_t)next(); break;                          /* set a byte */
        case 2: if (b->n) b->n = at; break;                                           /* truncate */
        case 3: {                                                                      /* interesting value */
            static const uint32_t vals[] = {0, 1, 0x7F, 0x80, 0xFF, 0xFFFF, 0x7FFFFFFF, 0xFFFFFFFF, 4096, 4097};
            if (b->n >= 4 && at + 4 <= b->n) {
                uint32_t v = vals[next() % 10];
                memcpy(b->p + at, &v, 4);
            }
            break;
        }
        case 4: {                                                                      /* duplicate a chunk */
            size_t len = 1 + (size_t)(next() % 64);
            /* Never realloc to 0 bytes: glibc frees the block and returns NULL. */
            if (at + len <= b->n) {
                uint8_t *g = realloc(b->p, b->n + len);
                if (!g) break;
                b->p = g;
                memmove(b->p + at + len, b->p + at, b->n - at);
                b->n += len;
            }
            break;
        }
        default: {                                                                     /* delete a chunk */
            size_t len = (size_t)(next() % 64);
            if (at + len <= b->n) {
                memmove(b->p + at, b->p + at + len, b->n - at - len);
                b->n -= len;
            }
        }
        }
    }
}

int main(int argc, char **argv) {
    uint64_t runs = 100000, seed = 1;
    const char *seed_dir = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--runs") && i + 1 < argc) runs = strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--seed") && i + 1 < argc) seed = strtoull(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--write-seeds") && i + 1 < argc) seed_dir = argv[++i];
    }
    rng = seed * 0x9E3779B97F4A7C15ull + 1;
    blob wal, seg;
    make_seeds(&wal, &seg);
    if (seed_dir) {  /* starting corpus for libFuzzer */
        char p[4096];
        snprintf(p, sizeof p, "%s/wal.bin", seed_dir);
        FILE *f = fopen(p, "wb");
        if (f) fwrite(wal.p, 1, wal.n, f), fclose(f);
        snprintf(p, sizeof p, "%s/segment.bin", seed_dir);
        f = fopen(p, "wb");
        if (f) fwrite(seg.p, 1, seg.n, f), fclose(f);
        free(wal.p);
        free(seg.p);
        return 0;
    }
    /* A pool of inputs: the target's seed plus mutants the target accepted (opened), so
     * mutations stack up without the pool filling with files that fail the first check.
     * Each slot owns its buffer; a replaced mutant is freed. */
    enum { POOL = 64 };
    blob pool[POOL] = {fuzz_seed_kind() ? seg : wal};
    free(fuzz_seed_kind() ? wal.p : seg.p);
    int npool = 1;
    for (uint64_t r = 0; r < runs; r++) {
        const blob *base = &pool[next() % (uint64_t)npool];
        blob b = {malloc(base->n ? base->n : 1), base->n};
        if (!b.p) return 2;
        memcpy(b.p, base->p, base->n);
        mutate(&b);
        LLVMFuzzerTestOneInput(b.p, b.n);
        if (fuzz_last_accepted() && next() % 10 == 0) {
            int slot;
            if (npool < POOL) {
                slot = npool++;
            } else {
                slot = 1 + (int)(next() % (POOL - 1));  /* never replace the seed */
                free(pool[slot].p);
            }
            pool[slot] = b;
        } else {
            free(b.p);
        }
    }
    for (int i = 0; i < npool; i++) free(pool[i].p);
    fuzz_report();
    printf("%" PRIu64 " inputs from seed %" PRIu64 ", no crashes\n", runs, seed);
    return 0;
}
