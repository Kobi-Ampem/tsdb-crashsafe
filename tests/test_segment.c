#define _DEFAULT_SOURCE
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "segment.h"
#include "test.h"

static char dir[] = "/tmp/tsdb-seg-XXXXXX", tmp[256], final[256];

static void patch_byte(uint64_t off, uint8_t mask) {
    tsdb_io *io = tsdb_io_posix();
    int fd;
    io->open(io, final, 0, &fd);
    uint64_t size;
    io->size(io, fd, &size);
    uint8_t *all = malloc(size);
    io->read(io, fd, all, size, 0);
    io->close(io, fd);
    all[off] ^= mask;
    unlink(final);
    io->open(io, final, 1, &fd);
    io->append(io, fd, all, size);
    io->close(io, fd);
    free(all);
}

int main(void) {
    tsdb_io *io = tsdb_io_posix();
    CHECK(mkdtemp(dir) != NULL);
    snprintf(tmp, sizeof tmp, "%s/seg.tmp", dir);
    snprintf(final, sizeof final, "%s/seg-1-1.tsd", dir);

    /* Three series: 10,000 points (3 blocks), 5 points, and none. */
    enum { N = 10000 };
    static tsdb_point a[N];
    for (int i = 0; i < N; i++) a[i] = (tsdb_point){1700000000000 + (int64_t)i * 1000, 20.0 + (i % 50) * 0.1};
    tsdb_point b[5] = {{-5, 1.0}, {0, -0.0}, {7, 3.25}, {8, 1e300}, {100, -2.5}};
    seg_input in[] = {{1, "node01.temp_c", a, N}, {2, "node01.state", b, 5}, {3, "empty.series", NULL, 0}};
    CHECK(segment_write(io, dir, tmp, final, 1, 3, in, 3) == 0);
    CHECK(access(tmp, F_OK) != 0);  /* renamed away */

    segment_t s;
    CHECK(segment_open(io, final, &s) == 0);
    CHECK(s.gen_lo == 1 && s.gen_hi == 3);
    CHECK(s.nblocks == 4 && s.nnames == 3);
    CHECK(strcmp(s.names[2].name, "empty.series") == 0 && s.names[2].id == 3);
    static int64_t ts[SEG_BLOCK_POINTS];
    static double v[SEG_BLOCK_POINTS];
    int ok = 1;
    size_t seen = 0;
    for (uint32_t i = 0; i < 3; i++) {
        CHECK(s.blocks[i].id == 1);
        CHECK(segment_read_block(&s, i, ts, v) == 0);
        for (uint32_t k = 0; k < s.blocks[i].count; k++, seen++)
            ok &= ts[k] == a[seen].ts && v[k] == a[seen].value;
    }
    CHECK(ok && seen == N);
    CHECK(segment_read_block(&s, 3, ts, v) == 0);
    CHECK(s.blocks[3].id == 2 && s.blocks[3].count == 5 && ts[0] == -5 && v[3] == 1e300);
    CHECK(memcmp(&v[1], &b[1].value, 8) == 0);  /* -0.0 kept bit for bit */
    uint64_t size = s.size;
    uint64_t block1 = s.blocks[1].off;
    segment_close(&s);

    /* A flipped bit inside a block: the block is rejected, the rest still reads. */
    patch_byte(block1 + 10, 0x04);
    CHECK(segment_open(io, final, &s) == 0);
    CHECK(segment_read_block(&s, 0, ts, v) == 0);
    CHECK(segment_read_block(&s, 1, ts, v) == -1);
    segment_close(&s);
    patch_byte(block1 + 10, 0x04);  /* undo */

    /* A flipped bit in the index or names, header or footer: the whole file is rejected. */
    uint64_t spots[] = {2, 20, size - SEG_FOOTER - 5, size - SEG_FOOTER - SEG_INDEX_ENTRY * 4 - 8,
                        size - 10, size - 1};
    for (size_t i = 0; i < sizeof spots / sizeof *spots; i++) {
        patch_byte(spots[i], 0x01);
        CHECK(segment_open(io, final, &s) == -1);
        patch_byte(spots[i], 0x01);
    }
    CHECK(segment_open(io, final, &s) == 0);
    segment_close(&s);

    /* A truncated file is rejected. */
    int fd;
    io->open(io, final, 0, &fd);
    io->truncate(io, fd, size - 1);
    io->close(io, fd);
    CHECK(segment_open(io, final, &s) == -1);

    /* A leftover temporary file from a crash does not end up inside the new segment. */
    io->open(io, tmp, 1, &fd);
    io->append(io, fd, "junk from before the crash", 26);
    io->close(io, fd);
    CHECK(segment_write(io, dir, tmp, final, 4, 4, in + 1, 1) == 0);
    CHECK(segment_open(io, final, &s) == 0 && s.nblocks == 1 && s.gen_lo == 4);
    segment_close(&s);

    unlink(final);
    rmdir(dir);
    return DONE();
}
