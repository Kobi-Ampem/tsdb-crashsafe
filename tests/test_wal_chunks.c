/* Replay reads the WAL in 1 MB chunks. Records of every size, many of them straddling a chunk
 * boundary, must come back intact; a torn tail far into a big file must still be cut. */
#include <stdlib.h>
#include <string.h>

#include "crc32c.h"
#include "faultfs.h"
#include "test.h"
#include "wal.h"

typedef struct {
    int n, bad;
    uint32_t *lens;
} seen_t;

static uint32_t len_of(int i) {
    /* Mostly small records, with some up to 200 KB to straddle chunk boundaries often. */
    return i % 13 == 0 ? 1000 + (uint32_t)(i * 7919) % 200000 : (uint32_t)(i * 31) % 300;
}

static int check(uint8_t type, const uint8_t *p, uint32_t len, void *arg) {
    seen_t *s = arg;
    if (type != WAL_POINT || len != len_of(s->n)) s->bad++;
    for (uint32_t k = 0; k < len; k++)
        if (p[k] != (uint8_t)(s->n + k)) {
            s->bad++;
            break;
        }
    s->n++;
    return 0;
}

int main(void) {
    faultfs *fs = faultfs_new();
    tsdb_io *io = faultfs_io(fs);
    wal_t w;
    CHECK(wal_open(io, "/db/wal", &w) == 0);
    static uint8_t payload[WAL_MAX_RECORD];
    int n = 0;
    uint64_t total = 0;
    while (total < 5u << 20) {  /* about 5 MB: five chunks */
        uint32_t len = len_of(n);
        for (uint32_t k = 0; k < len; k++) payload[k] = (uint8_t)(n + k);
        /* Records larger than the append buffer go straight to the file. */
        if (len + WAL_HEADER + 1 > WAL_BUFFER) {
            wal_flush(&w);
            uint8_t head[WAL_HEADER + 1];
            uint8_t *rec = malloc(len + 1);
            rec[0] = WAL_POINT;
            memcpy(rec + 1, payload, len);
            uint32_t L = len + 1, c = crc32c(0, rec, L);
            for (int i = 0; i < 4; i++) head[i] = (uint8_t)(L >> (8 * i)), head[4 + i] = (uint8_t)(c >> (8 * i));
            io->append(io, w.fd, head, WAL_HEADER);
            io->append(io, w.fd, rec, L);
            w.size += WAL_HEADER + L;
            free(rec);
        } else {
            CHECK(wal_append(&w, WAL_POINT, payload, len) == 0);
        }
        total += WAL_HEADER + 1 + len;
        n++;
    }
    CHECK(wal_close(&w) == 0);

    int fd;
    io->open(io, "/db/wal", 0, &fd);
    seen_t s = {0};
    uint64_t end;
    CHECK(wal_replay(io, fd, check, &s, &end) == 0);
    CHECK(s.n == n && s.bad == 0 && end == total);

    /* Cut the file in the middle of the last record: everything before it survives. */
    uint64_t last = len_of(n - 1) + WAL_HEADER + 1;
    io->truncate(io, fd, total - last / 2);
    s = (seen_t){0};
    CHECK(wal_replay(io, fd, check, &s, &end) == 0);
    CHECK(s.n == n - 1 && s.bad == 0 && end == total - last);
    io->close(io, fd);
    faultfs_free(fs);
    return DONE();
}
