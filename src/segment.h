#ifndef TSDB_SEGMENT_H
#define TSDB_SEGMENT_H

#include <stddef.h>
#include <stdint.h>

#include "io.h"
#include "memtable.h"

/* Immutable segment file:
 *   header  32 bytes: "TSDBSEG1", u32 version, u32 reserved, u64 gen_lo, u64 gen_hi
 *   blocks  Gorilla-compressed (timestamps then values) runs of up to SEG_BLOCK_POINTS points
 *   names   u32 count, then per series: u32 id, u16 length, name bytes
 *   index   per block, 40 bytes: u32 series id, u32 count, i64 min ts, i64 max ts,
 *           u64 offset, u32 length, u32 crc32c of the block
 *   footer  32 bytes: u64 names offset, u64 index offset, u32 block count,
 *           u32 crc32c of header + names + index, "TSDBEND1"
 * gen_lo..gen_hi is the range of WAL generations whose points the segment holds. */

#define SEG_BLOCK_POINTS 4096
#define SEG_HEADER 32
#define SEG_FOOTER 32
#define SEG_INDEX_ENTRY 40

typedef struct {
    uint32_t id;
    const char *name;
    const tsdb_point *pts;  /* sorted by timestamp, no duplicates */
    size_t n;
} seg_input;

/* Writes a segment atomically: to tmp_path, synced, renamed to final_path, directory synced. */
int segment_write(tsdb_io *io, const char *dir, const char *tmp_path, const char *final_path,
                  uint64_t gen_lo, uint64_t gen_hi, const seg_input *in, size_t nin);

typedef struct {
    uint32_t id, count, len, crc;
    int64_t min_ts, max_ts;
    uint64_t off;
} seg_block;

typedef struct {
    uint32_t id;
    char *name;
} seg_name;

typedef struct {
    tsdb_io *io;
    int fd;
    uint64_t gen_lo, gen_hi, size;
    seg_block *blocks;
    uint32_t nblocks;
    seg_name *names;
    uint32_t nnames;
} segment_t;

/* Opens and validates a segment (header, footer, names, index and their CRC). -1 if invalid. */
int segment_open(tsdb_io *io, const char *path, segment_t *s);

/* Reads block i into ts and v (each with room for blocks[i].count). -1 if corrupt. */
int segment_read_block(segment_t *s, uint32_t i, int64_t *ts, double *v);

void segment_close(segment_t *s);

#endif
