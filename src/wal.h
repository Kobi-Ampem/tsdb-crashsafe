#ifndef TSDB_WAL_H
#define TSDB_WAL_H

#include <stdint.h>

#include "io.h"

/* Write-ahead log. Each record on disk is
 *     [u32 length][u32 crc32c][u8 type][payload]
 * where length counts the type byte and the payload, and the CRC covers the same bytes.
 * Appends are buffered in memory and reach the file on wal_flush, wal_sync or a full buffer. */

enum { WAL_SERIES = 1, WAL_POINT = 2 };

#define WAL_HEADER 8
#define WAL_MAX_RECORD (1u << 20)  /* longer length fields are treated as garbage */
#define WAL_BUFFER (64u * 1024)

typedef struct {
    tsdb_io *io;
    int fd;
    uint64_t size;      /* bytes in the file */
    uint8_t *buf;       /* records not yet handed to the file */
    uint32_t buf_len;
} wal_t;

int wal_open(tsdb_io *io, const char *path, wal_t *w);
int wal_append(wal_t *w, uint8_t type, const void *payload, uint32_t len);
int wal_flush(wal_t *w);   /* hand buffered records to the file (not yet durable) */
int wal_sync(wal_t *w);    /* flush, then make everything so far durable */
int wal_close(wal_t *w);

typedef int (*wal_record_cb)(uint8_t type, const uint8_t *payload, uint32_t len, void *arg);

/* Calls cb for each intact record from the start of the file and stops at the end or at the
 * first record whose length or CRC is wrong. *valid_end is the offset just past the last good
 * record. Returns -1 only on I/O errors or if cb fails. */
int wal_replay(tsdb_io *io, int fd, wal_record_cb cb, void *arg, uint64_t *valid_end);

/* Open an existing log after a crash: replay every intact record through cb, then truncate
 * the file at the first damaged record (a torn tail from a power cut) and sync, so new records
 * follow good ones. *dropped is the number of bytes cut off. Leaves w open for appending. */
int wal_recover(tsdb_io *io, const char *path, wal_record_cb cb, void *arg, wal_t *w,
                uint64_t *dropped);

#endif
