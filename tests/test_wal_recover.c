#define _DEFAULT_SOURCE
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "test.h"
#include "wal.h"

static int count(uint8_t type, const uint8_t *payload, uint32_t len, void *arg) {
    (void)type, (void)payload, (void)len;
    (*(int *)arg)++;
    return 0;
}

static tsdb_io *io;
static char path[256];

/* Three records; returns the file size after the second one. */
static uint64_t write_three(void) {
    wal_t w;
    unlink(path);
    wal_open(io, path, &w);
    wal_append(&w, WAL_POINT, "first", 5);
    wal_append(&w, WAL_POINT, "second", 6);
    wal_sync(&w);
    uint64_t after_two = w.size;
    wal_append(&w, WAL_POINT, "third record", 12);
    wal_close(&w);
    return after_two;
}

static void cut_file(uint64_t len) {
    int fd;
    io->open(io, path, 0, &fd);
    io->truncate(io, fd, len);
    io->close(io, fd);
}

int main(void) {
    io = tsdb_io_posix();
    char dir[] = "/tmp/tsdb-walr-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    snprintf(path, sizeof path, "%s/wal-1.log", dir);

    /* A power cut can tear the last record anywhere: in its header or its body. */
    uint64_t two = write_three();
    uint64_t full = two + WAL_HEADER + 1 + 12;
    for (uint64_t cut = two; cut < full; cut++) {
        write_three();
        cut_file(cut);
        wal_t w;
        int n = 0;
        uint64_t dropped = 99;
        CHECK(wal_recover(io, path, count, &n, &w, &dropped) == 0);
        CHECK(n == 2);
        CHECK(dropped == cut - two);
        CHECK(w.size == two);
        /* New records go straight after the good ones and replay cleanly. */
        CHECK(wal_append(&w, WAL_POINT, "after", 5) == 0);
        CHECK(wal_close(&w) == 0);
        n = 0;
        CHECK(wal_recover(io, path, count, &n, &w, &dropped) == 0);
        CHECK(n == 3 && dropped == 0);
        wal_close(&w);
    }

    /* Garbage after the last record (a write that landed only in part) is cut off. */
    write_three();
    int fd;
    io->open(io, path, 0, &fd);
    io->append(io, fd, "\x07\x00\x00\x00garbage", 11);
    io->close(io, fd);
    wal_t w;
    int n = 0;
    uint64_t dropped;
    CHECK(wal_recover(io, path, count, &n, &w, &dropped) == 0);
    CHECK(n == 3 && dropped == 11);
    wal_close(&w);

    /* A flipped bit inside the second record: replay stops before it, and says how much
     * it dropped, so the caller can report the loss. */
    write_three();
    io->open(io, path, 0, &fd);
    uint8_t buf[256];
    uint64_t size;
    io->size(io, fd, &size);
    io->read(io, fd, buf, size, 0);
    io->close(io, fd);
    buf[WAL_HEADER + 1 + 5 + WAL_HEADER + 2] ^= 0x01;
    unlink(path);
    io->open(io, path, 1, &fd);
    io->append(io, fd, buf, size);
    io->close(io, fd);
    n = 0;
    CHECK(wal_recover(io, path, count, &n, &w, &dropped) == 0);
    CHECK(n == 1);
    CHECK(dropped == size - (WAL_HEADER + 1 + 5));
    wal_close(&w);

    unlink(path);
    rmdir(dir);
    return DONE();
}
