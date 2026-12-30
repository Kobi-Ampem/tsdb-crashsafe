#include <stdlib.h>
#include <string.h>

#include "bits.h"
#include "codec.h"
#include "crc32c.h"
#include "gorilla.h"
#include "segment.h"

/* 8-byte magic numbers; only the first 8 bytes (not the terminating NUL) go to disk. */
static const char HEAD_MAGIC[] = "TSDBSEG1", FOOT_MAGIC[] = "TSDBEND1";

/* Growable byte buffer for the names, index and footer sections. */
typedef struct {
    uint8_t *p;
    size_t len, cap;
    int bad;
} buf_t;

static uint8_t *buf_room(buf_t *b, size_t n) {
    if (b->bad) return NULL;
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap * 2 : 1024;
        while (cap < b->len + n) cap *= 2;
        uint8_t *grown = realloc(b->p, cap);
        if (!grown) {
            b->bad = 1;
            return NULL;
        }
        b->p = grown;
        b->cap = cap;
    }
    uint8_t *at = b->p + b->len;
    b->len += n;
    return at;
}

int segment_write(tsdb_io *io, const char *dir, const char *tmp_path, const char *final_path,
                  uint64_t gen_lo, uint64_t gen_hi, const seg_input *in, size_t nin) {
    io->unlink(io, tmp_path);  /* a leftover from an earlier crash; absent is fine */
    int fd;
    if (io->open(io, tmp_path, 1, &fd) != 0) return -1;
    int rc = -1;
    buf_t names = {0}, index = {0};
    uint8_t header[SEG_HEADER] = {0};
    memcpy(header, HEAD_MAGIC, 8);
    put_u32(header + 8, 1);
    put_u64(header + 16, gen_lo);
    put_u64(header + 24, gen_hi);
    if (io->append(io, fd, header, sizeof header) != 0) goto out;
    uint64_t off = SEG_HEADER;
    uint32_t nblocks = 0;

    uint8_t *p = buf_room(&names, 4);
    if (p) put_u32(p, (uint32_t)nin);
    for (size_t i = 0; i < nin; i++) {
        size_t len = strlen(in[i].name);
        p = buf_room(&names, 6 + len);
        if (!p) goto out;
        put_u32(p, in[i].id);
        put_u16(p + 4, (uint16_t)len);
        memcpy(p + 6, in[i].name, len);

        for (size_t start = 0; start < in[i].n; start += SEG_BLOCK_POINTS) {
            size_t count = in[i].n - start < SEG_BLOCK_POINTS ? in[i].n - start : SEG_BLOCK_POINTS;
            const tsdb_point *pts = in[i].pts + start;
            int64_t ts[SEG_BLOCK_POINTS];
            double v[SEG_BLOCK_POINTS];
            for (size_t k = 0; k < count; k++) {
                ts[k] = pts[k].ts;
                v[k] = pts[k].value;
            }
            bitwriter w;
            bw_init(&w);
            gorilla_put_ts(&w, ts, count);
            gorilla_put_values(&w, v, count);
            size_t bytes = bw_bytes(&w);
            int ok = !w.bad && io->append(io, fd, w.buf, bytes) == 0;
            uint32_t crc = ok ? crc32c(0, w.buf, bytes) : 0;
            bw_free(&w);
            p = buf_room(&index, SEG_INDEX_ENTRY);
            if (!ok || !p) goto out;
            put_u32(p, in[i].id);
            put_u32(p + 4, (uint32_t)count);
            put_u64(p + 8, (uint64_t)ts[0]);
            put_u64(p + 16, (uint64_t)ts[count - 1]);
            put_u64(p + 24, off);
            put_u32(p + 32, (uint32_t)bytes);
            put_u32(p + 36, crc);
            off += bytes;
            nblocks++;
        }
    }
    if (names.bad || index.bad) goto out;
    uint64_t names_off = off, index_off = off + names.len;
    uint8_t footer[SEG_FOOTER];
    uint32_t crc = crc32c(crc32c(crc32c(0, header, sizeof header), names.p, names.len), index.p, index.len);
    put_u64(footer, names_off);
    put_u64(footer + 8, index_off);
    put_u32(footer + 16, nblocks);
    put_u32(footer + 20, crc);
    memcpy(footer + 24, FOOT_MAGIC, 8);
    if (io->append(io, fd, names.p, names.len) != 0 || io->append(io, fd, index.p, index.len) != 0 ||
        io->append(io, fd, footer, sizeof footer) != 0 || io->sync(io, fd) != 0)
        goto out;
    rc = 0;
out:
    free(names.p);
    free(index.p);
    if (io->close(io, fd) != 0) rc = -1;
    if (rc == 0) rc = io->rename(io, tmp_path, final_path) == 0 && io->sync_dir(io, dir) == 0 ? 0 : -1;
    return rc;
}

static void free_parsed(segment_t *s) {
    for (uint32_t i = 0; i < s->nnames; i++) free(s->names[i].name);
    free(s->names);
    free(s->blocks);
    s->names = NULL;
    s->blocks = NULL;
}

int segment_open(tsdb_io *io, const char *path, segment_t *s) {
    memset(s, 0, sizeof *s);
    s->io = io;
    if (io->open(io, path, 0, &s->fd) != 0) return -1;
    uint8_t header[SEG_HEADER], footer[SEG_FOOTER], *meta = NULL;
    if (io->size(io, s->fd, &s->size) != 0 || s->size < SEG_HEADER + SEG_FOOTER) goto bad;
    if (io->read(io, s->fd, header, SEG_HEADER, 0) != SEG_HEADER ||
        io->read(io, s->fd, footer, SEG_FOOTER, s->size - SEG_FOOTER) != SEG_FOOTER)
        goto bad;
    if (memcmp(header, HEAD_MAGIC, 8) != 0 || get_u32(header + 8) != 1 || memcmp(footer + 24, FOOT_MAGIC, 8) != 0)
        goto bad;
    uint64_t names_off = get_u64(footer), index_off = get_u64(footer + 8), end = s->size - SEG_FOOTER;
    uint32_t nblocks = get_u32(footer + 16);
    if (names_off < SEG_HEADER || names_off > index_off || index_off > end ||
        (end - index_off) != (uint64_t)nblocks * SEG_INDEX_ENTRY || end - names_off > (64u << 20))
        goto bad;
    size_t mlen = (size_t)(end - names_off);
    meta = malloc(mlen ? mlen : 1);
    if (!meta || io->read(io, s->fd, meta, mlen, names_off) != (int64_t)mlen) goto bad;
    if (!CRC_MATCHES(crc32c(crc32c(0, header, SEG_HEADER), meta, mlen), get_u32(footer + 20))) goto bad;
    s->gen_lo = get_u64(header + 16);
    s->gen_hi = get_u64(header + 24);

    /* Names. */
    size_t nlen = (size_t)(index_off - names_off), at = 4;
    if (nlen < 4) goto bad;
    uint32_t nnames = get_u32(meta);
    if (nnames > nlen / 6) goto bad;
    s->names = calloc(nnames ? nnames : 1, sizeof *s->names);
    if (!s->names) goto bad;
    for (uint32_t i = 0; i < nnames; i++) {
        if (at + 6 > nlen) goto bad;
        uint32_t id = get_u32(meta + at);
        uint16_t len = get_u16(meta + at + 4);
        if (len == 0 || at + 6 + len > nlen) goto bad;
        s->names[i].id = id;
        s->names[i].name = malloc((size_t)len + 1);
        if (!s->names[i].name) goto bad;
        memcpy(s->names[i].name, meta + at + 6, len);
        s->names[i].name[len] = '\0';
        s->nnames = i + 1;
        at += 6 + (size_t)len;
    }
    if (at != nlen) goto bad;

    /* Index. */
    s->blocks = calloc(nblocks ? nblocks : 1, sizeof *s->blocks);
    if (!s->blocks) goto bad;
    const uint8_t *ix = meta + nlen;
    for (uint32_t i = 0; i < nblocks; i++, ix += SEG_INDEX_ENTRY) {
        seg_block *b = &s->blocks[i];
        b->id = get_u32(ix);
        b->count = get_u32(ix + 4);
        b->min_ts = (int64_t)get_u64(ix + 8);
        b->max_ts = (int64_t)get_u64(ix + 16);
        b->off = get_u64(ix + 24);
        b->len = get_u32(ix + 32);
        b->crc = get_u32(ix + 36);
        /* Subtract rather than add: off + len can wrap round 64 bits and look small. */
        if (b->count == 0 || b->count > SEG_BLOCK_POINTS || b->min_ts > b->max_ts ||
            b->off < SEG_HEADER || b->off > names_off || b->len > names_off - b->off)
            goto bad;
    }
    s->nblocks = nblocks;
    free(meta);
    return 0;
bad:
    free(meta);
    free_parsed(s);
    io->close(io, s->fd);
    return -1;
}

int segment_read_block(segment_t *s, uint32_t i, int64_t *ts, double *v) {
    if (i >= s->nblocks) return -1;
    const seg_block *b = &s->blocks[i];
    uint8_t *data = malloc(b->len ? b->len : 1);
    if (!data) return -1;
    int rc = -1;
    if (s->io->read(s->io, s->fd, data, b->len, b->off) != (int64_t)b->len) goto out;
    if (!CRC_MATCHES(crc32c(0, data, b->len), b->crc)) goto out;
    bitreader r;
    br_init(&r, data, b->len);
    if (gorilla_get_ts(&r, ts, b->count) != 0 || gorilla_get_values(&r, v, b->count) != 0) goto out;
    if (ts[0] != b->min_ts || ts[b->count - 1] != b->max_ts) goto out;
    rc = 0;
out:
    free(data);
    return rc;
}

void segment_close(segment_t *s) {
    free_parsed(s);
    s->io->close(s->io, s->fd);
}
