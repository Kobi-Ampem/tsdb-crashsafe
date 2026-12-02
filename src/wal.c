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

int wal_replay(tsdb_io *io, int fd, wal_record_cb cb, void *arg, uint64_t *valid_end) {
    uint64_t size, off = 0;
    if (io->size(io, fd, &size) != 0) return -1;
    uint8_t header[WAL_HEADER];
    uint8_t *body = malloc(WAL_MAX_RECORD);
    if (!body) return -1;
    int rc = 0;
    while (off + WAL_HEADER <= size) {
        if (io->read(io, fd, header, WAL_HEADER, off) != WAL_HEADER) { rc = -1; break; }
        uint32_t len = get_u32(header);
        if (len == 0 || len > WAL_MAX_RECORD || off + WAL_HEADER + len > size) break;
        if (io->read(io, fd, body, len, off + WAL_HEADER) != (int64_t)len) { rc = -1; break; }
        if (!CRC_MATCHES(crc32c(0, body, len), get_u32(header + 4))) break;
        if (cb(body[0], body + 1, len - 1, arg) != 0) { rc = -1; break; }
        off += WAL_HEADER + len;
    }
    free(body);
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
