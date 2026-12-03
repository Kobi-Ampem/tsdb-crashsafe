#include <stdlib.h>
#include <string.h>

#include "codec.h"
#include "crc32c.h"
#include "wal.h"

int wal_open(tsdb_io *io, const char *path, wal_t *w) {
    memset(w, 0, sizeof *w);
    w->io = io;
    if (io->open(io, path, 1, &w->fd) != 0) return -1;
    if (io->size(io, w->fd, &w->size) != 0) goto fail;
    w->buf = malloc(WAL_BUFFER);
    if (!w->buf) goto fail;
    return 0;
fail:
    io->close(io, w->fd);
    return -1;
}

int wal_flush(wal_t *w) {
    if (w->buf_len == 0) return 0;
    if (w->io->append(w->io, w->fd, w->buf, w->buf_len) != 0) return -1;
    w->size += w->buf_len;
    w->buf_len = 0;
    return 0;
}

int wal_append(wal_t *w, uint8_t type, const void *payload, uint32_t len) {
    uint32_t total = WAL_HEADER + 1 + len;
    if (1 + len > WAL_MAX_RECORD) return -1;
    if (w->buf_len + total > WAL_BUFFER && wal_flush(w) != 0) return -1;
    if (total > WAL_BUFFER) return -1;
    uint8_t *p = w->buf + w->buf_len;
    p[WAL_HEADER] = type;
    memcpy(p + WAL_HEADER + 1, payload, len);
    put_u32(p, 1 + len);
    put_u32(p + 4, crc32c(0, p + WAL_HEADER, 1 + len));
    w->buf_len += total;
    return 0;
}

int wal_sync(wal_t *w) {
    if (wal_flush(w) != 0) return -1;
    return w->io->sync(w->io, w->fd);
}

int wal_close(wal_t *w) {
    int rc = wal_flush(w);
    if (w->io->close(w->io, w->fd) != 0) rc = -1;
    free(w->buf);
    w->buf = NULL;
    return rc;
}

/* Replay reads the file in large chunks: one read per record pair (header, body) made 64 MB of
 * WAL take 3.6 s to open (4.4 million reads); see docs/LOG.md. */
#define REPLAY_CHUNK (1u << 20)

int wal_replay(tsdb_io *io, int fd, wal_record_cb cb, void *arg, uint64_t *valid_end) {
    uint64_t size, off = 0;
    if (io->size(io, fd, &size) != 0) return -1;
    /* Room for one chunk plus the longest record, so any record fits after a refill. */
    size_t cap = REPLAY_CHUNK + WAL_HEADER + WAL_MAX_RECORD;
    uint8_t *buf = malloc(cap);
    if (!buf) return -1;
    uint64_t buf_off = 0;  /* file offset of buf[0] */
    size_t have = 0;       /* bytes in buf */
    int rc = 0;
    while (off + WAL_HEADER <= size) {
        /* Make sure the header, and then the whole record, are in the buffer. */
        size_t need = WAL_HEADER;
        for (int pass = 0; pass < 2; pass++) {
            size_t at = (size_t)(off - buf_off);
            if (at + need > have) {
                memmove(buf, buf + at, have - at);
                have -= at;
                buf_off = off;
                uint64_t left = size - (buf_off + have);
                size_t want = cap - have < left ? cap - have : (size_t)left;
                int64_t got = io->read(io, fd, buf + have, want, buf_off + have);
                if (got < 0) { rc = -1; goto out; }
                have += (size_t)got;
            }
            if (pass == 0) {
                uint32_t len = get_u32(buf + (off - buf_off));
                if (len == 0 || len > WAL_MAX_RECORD || off + WAL_HEADER + len > size) goto out;
                need = WAL_HEADER + len;
            }
        }
        const uint8_t *rec = buf + (off - buf_off);
        uint32_t len = get_u32(rec);
        if ((size_t)(off - buf_off) + WAL_HEADER + len > have) goto out;  /* short read: stop */
        if (!CRC_MATCHES(crc32c(0, rec + WAL_HEADER, len), get_u32(rec + 4))) goto out;
        if (cb(rec[WAL_HEADER], rec + WAL_HEADER + 1, len - 1, arg) != 0) { rc = -1; goto out; }
        off += WAL_HEADER + len;
    }
out:
    free(buf);
    *valid_end = off;
    return rc;
}

int wal_recover(tsdb_io *io, const char *path, wal_record_cb cb, void *arg, wal_t *w,
                uint64_t *dropped) {
    if (wal_open(io, path, w) != 0) return -1;
    uint64_t end;
    if (wal_replay(io, w->fd, cb, arg, &end) != 0) goto fail;
    *dropped = w->size - end;
    if (end < w->size) {
        if (io->truncate(io, w->fd, end) != 0 || io->sync(io, w->fd) != 0) goto fail;
        w->size = end;
    }
    return 0;
fail:
    wal_close(w);
    return -1;
}
