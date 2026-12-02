#define _DEFAULT_SOURCE
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "faultfs.h"
#include "test.h"

static char out[] = "/tmp/tsdb-ffs-XXXXXX";

static void clear_out(void) {
    DIR *d = opendir(out);
    struct dirent *e;
    char p[512];
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", out, e->d_name);
        unlink(p);
    }
    closedir(d);
}

/* Size of out/name after materializing, or -1 if the file does not exist. */
static long survived(faultfs *fs, const char *name, uint64_t seed, char *content) {
    clear_out();
    faultfs_materialize(fs, "/db", out, seed);
    char p[512];
    snprintf(p, sizeof p, "%s/%s", out, name);
    FILE *f = fopen(p, "rb");
    if (!f) return -1;
    long n = (long)fread(content ? content : (char[4096]){0}, 1, 4096, f);
    fclose(f);
    return n;
}

int main(void) {
    CHECK(mkdtemp(out) != NULL);

    /* Synced data and a synced directory entry always survive. */
    faultfs *fs = faultfs_new();
    tsdb_io *io = faultfs_io(fs);
    int fd;
    CHECK(io->open(io, "/db/a", 1, &fd) == 0);
    CHECK(io->append(io, fd, "durable!", 8) == 0);
    CHECK(io->sync(io, fd) == 0);
    CHECK(io->sync_dir(io, "/db") == 0);
    char buf[4096];
    for (uint64_t s = 0; s < 20; s++) {
        CHECK(survived(fs, "a", s, buf) == 8);
        CHECK(memcmp(buf, "durable!", 8) == 0);
    }

    /* Unsynced appends survive as any prefix, sometimes zero-filled; never anything else. */
    CHECK(io->append(io, fd, "0123456789", 10) == 0);
    int seen_len[11] = {0}, zero_filled = 0, bad = 0;
    for (uint64_t s = 0; s < 400; s++) {
        long n = survived(fs, "a", s, buf);
        if (n < 8 || n > 18 || memcmp(buf, "durable!", 8) != 0) { bad++; continue; }
        seen_len[n - 8]++;
        if (n > 8 && memcmp(buf + 8, "0123456789", (size_t)(n - 8)) != 0) {
            int all_zero = 1;
            for (long i = 8; i < n; i++) all_zero &= buf[i] == 0;
            if (all_zero) zero_filled++;
            else bad++;
        }
    }
    CHECK(bad == 0);
    int lengths = 0;
    for (int i = 0; i <= 10; i++) lengths += seen_len[i] > 0;
    CHECK(lengths == 11);   /* every prefix length happens */
    CHECK(zero_filled > 0);

    /* A file created without syncing its directory may vanish. */
    CHECK(io->open(io, "/db/b", 1, &fd) == 0);
    CHECK(io->append(io, fd, "x", 1) == 0);
    CHECK(io->sync(io, fd) == 0);
    int gone = 0, there = 0;
    for (uint64_t s = 0; s < 100; s++) {
        if (survived(fs, "b", s, NULL) < 0) gone++;
        else there++;
    }
    CHECK(gone > 0 && there > 0);
    CHECK(io->sync_dir(io, "/db") == 0);
    for (uint64_t s = 0; s < 50; s++) CHECK(survived(fs, "b", s, NULL) == 1);

    /* An unsynced rename is atomic: exactly one of the two names exists afterwards. */
    CHECK(io->rename(io, "/db/b", "/db/c") == 0);
    int old_name = 0, new_name = 0, both_or_none = 0;
    for (uint64_t s = 0; s < 200; s++) {
        int b = survived(fs, "b", s, NULL) >= 0;
        int c = survived(fs, "c", s, NULL) >= 0;
        if (b && !c) old_name++;
        else if (c && !b) new_name++;
        else both_or_none++;
    }
    CHECK(old_name > 0 && new_name > 0 && both_or_none == 0);

    /* A truncate not yet synced: either the old or the new length, nothing in between. */
    CHECK(io->open(io, "/db/a", 0, &fd) == 0);
    CHECK(io->sync(io, fd) == 0);            /* a is now 18 bytes, durable */
    CHECK(io->truncate(io, fd, 4) == 0);
    int odd = 0;
    for (uint64_t s = 0; s < 100; s++) {
        long n = survived(fs, "a", s, NULL);
        odd += n != 4 && n != 18;
    }
    CHECK(odd == 0);

    /* Syncing a file that was never written is fine (and survives as an empty file). */
    CHECK(io->open(io, "/db/empty", 1, &fd) == 0);
    CHECK(io->append(io, fd, "", 0) == 0);
    CHECK(io->sync(io, fd) == 0);
    CHECK(io->sync_dir(io, "/db") == 0);
    CHECK(survived(fs, "empty", 1, NULL) == 0);

    /* Power cut: the n-th mutating operation and everything after it fail. */
    faultfs_free(fs);
    fs = faultfs_new();
    io = faultfs_io(fs);
    faultfs_cut_power_after(fs, 3);
    CHECK(io->open(io, "/db/a", 1, &fd) == 0);   /* op 1 */
    CHECK(io->append(io, fd, "ab", 2) == 0);     /* op 2 */
    CHECK(io->sync(io, fd) == -1);               /* op 3: the power goes */
    CHECK(!faultfs_powered(fs));
    CHECK(io->append(io, fd, "c", 1) == -1);
    uint64_t size;
    CHECK(io->size(io, fd, &size) == -1);
    CHECK(faultfs_ops(fs) == 3);
    faultfs_free(fs);

    clear_out();
    rmdir(out);
    return DONE();
}
