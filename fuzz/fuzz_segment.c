/* Fuzz target: arbitrary bytes as a segment file; open it and read every block. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "faultfs.h"
#include "segment.h"

/* Which valid file the local driver starts mutating from: 0 a WAL, 1 a segment. */
int fuzz_seed_kind(void) { return 1; }

/* How far inputs get, reported by the local driver. */
static unsigned long inputs, opened, blocks_read, blocks_decoded;
static int accepted;  /* the last input opened */

int fuzz_last_accepted(void) { return accepted; }

void fuzz_report(void) {
    printf("segment: %lu inputs, %lu opened, %lu blocks read, %lu decoded\n", inputs, opened,
           blocks_read, blocks_decoded);
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    inputs++;
    accepted = 0;
    faultfs *fs = faultfs_new();
    tsdb_io *io = faultfs_io(fs);
    int fd;
    io->open(io, "/db/seg.tsd", 1, &fd);
    io->append(io, fd, data, size);
    io->close(io, fd);
    segment_t s;
    if (segment_open(io, "/db/seg.tsd", &s) == 0) {
        static int64_t ts[SEG_BLOCK_POINTS];
        static double v[SEG_BLOCK_POINTS];
        opened++;
        accepted = 1;
        for (uint32_t i = 0; i < s.nblocks; i++, blocks_read++)
            blocks_decoded += segment_read_block(&s, i, ts, v) == 0;
        segment_close(&s);
    }
    faultfs_free(fs);
    return 0;
}
