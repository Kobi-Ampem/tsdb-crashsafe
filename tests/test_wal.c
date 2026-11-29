#define _DEFAULT_SOURCE
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "test.h"
#include "wal.h"

typedef struct {
    int n;
    uint8_t types[64];
    uint32_t lens[64];
    char payloads[64][64];
} seen_t;

static int collect(uint8_t type, const uint8_t *payload, uint32_t len, void *arg) {
    seen_t *s = arg;
    s->types[s->n] = type;
    s->lens[s->n] = len;
    memcpy(s->payloads[s->n], payload, len);
    s->n++;
    return 0;
}

int main(void) {
    tsdb_io *io = tsdb_io_posix();
    char dir[] = "/tmp/tsdb-wal-XXXXXX", path[256];
    CHECK(mkdtemp(dir) != NULL);
    snprintf(path, sizeof path, "%s/wal-1.log", dir);

    wal_t w;
    CHECK(wal_open(io, path, &w) == 0);
    CHECK(wal_append(&w, WAL_SERIES, "node01.temp_c", 13) == 0);
    CHECK(wal_append(&w, WAL_POINT, "0123456789abcdefghij", 20) == 0);
    CHECK(w.size == 0);              /* still buffered */
    CHECK(wal_sync(&w) == 0);
    CHECK(w.size == 2 * (WAL_HEADER + 1) + 13 + 20);
    CHECK(wal_append(&w, WAL_POINT, "", 0) == 0);  /* empty payload is allowed */
    CHECK(wal_close(&w) == 0);       /* close flushes */

    int fd;
    CHECK(io->open(io, path, 0, &fd) == 0);
    seen_t s = {0};
    uint64_t end = 0;
    CHECK(wal_replay(io, fd, collect, &s, &end) == 0);
    CHECK(s.n == 3);
    CHECK(s.types[0] == WAL_SERIES && s.lens[0] == 13 && memcmp(s.payloads[0], "node01.temp_c", 13) == 0);
    CHECK(s.types[1] == WAL_POINT && s.lens[1] == 20);
    CHECK(s.types[2] == WAL_POINT && s.lens[2] == 0);
    uint64_t size;
    io->size(io, fd, &size);
    CHECK(end == size);
    io->close(io, fd);

    /* More records than one buffer holds: the buffer flushes itself. */
    char big[1000];
    memset(big, 'x', sizeof big);
    CHECK(wal_open(io, path, &w) == 0);
    uint64_t before = w.size;
    for (int i = 0; i < 100; i++) CHECK(wal_append(&w, WAL_POINT, big, sizeof big) == 0);
    CHECK(w.size > before);
    CHECK(wal_close(&w) == 0);

    unlink(path);
    rmdir(dir);
    return DONE();
}
