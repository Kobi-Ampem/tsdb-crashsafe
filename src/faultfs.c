#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "faultfs.h"

typedef struct {
    uint8_t *data;    /* content as the program sees it */
    uint64_t len, cap;
    uint8_t *synced;  /* content as of the last sync */
    uint64_t synced_len;
} inode_t;

typedef struct {
    char *path;
    int ino;
} entry_t;

typedef enum { OP_LINK, OP_UNLINK } op_kind;

typedef struct {
    op_kind kind;
    char *path;  /* full path of the entry */
    int ino;     /* for OP_LINK */
} dirop_t;

struct faultfs {
    tsdb_io io;
    inode_t *inodes;
    int ninodes;
    entry_t *cur;      /* directory entries now */
    int ncur;
    entry_t *dur;      /* directory entries as of the last sync_dir */
    int ndur;
    dirop_t *pending;  /* entry changes not yet made durable, oldest first */
    int npending;
    int *fds;          /* fd -> inode, -1 if closed */
    int nfds;
    uint64_t ops, cut_at;
};

#define FS(io) ((faultfs *)(io)->ctx)

static uint64_t rng_next(uint64_t *s) {  /* xorshift64* */
    *s ^= *s >> 12;
    *s ^= *s << 25;
    *s ^= *s >> 27;
    return *s * 2685821657736338717ull;
}

/* Counts a mutating operation; returns 0 if the power is still on. */
static int tick(faultfs *fs) {
    if (fs->cut_at && fs->ops + 1 >= fs->cut_at) {
        fs->ops = fs->cut_at;
        return -1;
    }
    fs->ops++;
    return 0;
}

static int find(entry_t *e, int n, const char *path) {
    for (int i = 0; i < n; i++)
        if (strcmp(e[i].path, path) == 0) return i;
    return -1;
}

static void dir_of(const char *path, char *out, size_t cap) {
    const char *slash = strrchr(path, '/');
    size_t n = slash ? (size_t)(slash - path) : 0;
    if (n >= cap) n = cap - 1;
    memcpy(out, path, n);
    out[n] = '\0';
}

static int set_entry(entry_t **e, int *n, const char *path, int ino) {
    int i = find(*e, *n, path);
    if (i >= 0) {
        (*e)[i].ino = ino;
        return 0;
    }
    entry_t *grown = realloc(*e, (size_t)(*n + 1) * sizeof **e);
    if (!grown) return -1;
    *e = grown;
    (*e)[*n].path = strdup(path);
    (*e)[*n].ino = ino;
    (*n)++;
    return 0;
}

static void remove_entry(entry_t *e, int *n, const char *path) {
    int i = find(e, *n, path);
    if (i < 0) return;
    free(e[i].path);
    e[i] = e[--(*n)];
}

static int push_op(faultfs *fs, op_kind kind, const char *path, int ino) {
    dirop_t *grown = realloc(fs->pending, (size_t)(fs->npending + 1) * sizeof *grown);
    if (!grown) return -1;
    fs->pending = grown;
    fs->pending[fs->npending++] = (dirop_t){kind, strdup(path), ino};
    return 0;
}

static int f_mkdir(tsdb_io *io, const char *path) {
    (void)io, (void)path;
    return 0;
}

static int new_fd(faultfs *fs, int ino) {
    for (int i = 0; i < fs->nfds; i++)
        if (fs->fds[i] < 0) {
            fs->fds[i] = ino;
            return i;
        }
    int *grown = realloc(fs->fds, (size_t)(fs->nfds + 1) * sizeof *grown);
    if (!grown) return -1;
    fs->fds = grown;
    fs->fds[fs->nfds] = ino;
    return fs->nfds++;
}

static int f_open(tsdb_io *io, const char *path, int create, int *fd) {
    faultfs *fs = FS(io);
    int i = find(fs->cur, fs->ncur, path);
    int ino;
    if (i >= 0) {
        if (!faultfs_powered(fs)) return -1;
        ino = fs->cur[i].ino;
    } else {
        if (!create || tick(fs) != 0) return -1;
        inode_t *grown = realloc(fs->inodes, (size_t)(fs->ninodes + 1) * sizeof *grown);
        if (!grown) return -1;
        fs->inodes = grown;
        memset(&fs->inodes[fs->ninodes], 0, sizeof *fs->inodes);
        ino = fs->ninodes++;
        if (set_entry(&fs->cur, &fs->ncur, path, ino) != 0) return -1;
        if (push_op(fs, OP_LINK, path, ino) != 0) return -1;
    }
    *fd = new_fd(fs, ino);
    return *fd < 0 ? -1 : 0;
}

static inode_t *inode_of(faultfs *fs, int fd) {
    if (fd < 0 || fd >= fs->nfds || fs->fds[fd] < 0) return NULL;
    return &fs->inodes[fs->fds[fd]];
}

static int64_t f_read(tsdb_io *io, int fd, void *buf, size_t len, uint64_t off) {
    faultfs *fs = FS(io);
    inode_t *n = inode_of(fs, fd);
    if (!n || !faultfs_powered(fs)) return -1;
    if (off >= n->len) return 0;
    uint64_t avail = n->len - off;
    size_t take = len < avail ? len : (size_t)avail;
    memcpy(buf, n->data + off, take);
    return (int64_t)take;
}

static int f_size(tsdb_io *io, int fd, uint64_t *size) {
    faultfs *fs = FS(io);
    inode_t *n = inode_of(fs, fd);
    if (!n || !faultfs_powered(fs)) return -1;
    *size = n->len;
    return 0;
}

static int f_append(tsdb_io *io, int fd, const void *buf, size_t len) {
    faultfs *fs = FS(io);
    inode_t *n = inode_of(fs, fd);
    if (!n || tick(fs) != 0) return -1;
    if (len == 0) return 0;  /* nothing to copy, and data may still be NULL */
    if (n->len + len > n->cap) {
        uint64_t cap = n->cap ? n->cap : 4096;
        while (cap < n->len + len) cap *= 2;
        uint8_t *grown = realloc(n->data, cap);
        if (!grown) return -1;
        n->data = grown;
        n->cap = cap;
    }
    memcpy(n->data + n->len, buf, len);
    n->len += len;
    return 0;
}

static int f_truncate(tsdb_io *io, int fd, uint64_t len) {
    faultfs *fs = FS(io);
    inode_t *n = inode_of(fs, fd);
    if (!n || tick(fs) != 0 || len > n->len) return -1;
    n->len = len;
    return 0;
}

static int f_sync(tsdb_io *io, int fd) {
    faultfs *fs = FS(io);
    inode_t *n = inode_of(fs, fd);
    if (!n || tick(fs) != 0) return -1;
    uint8_t *copy = malloc(n->len ? n->len : 1);
    if (!copy) return -1;
    if (n->len) memcpy(copy, n->data, n->len);  /* data is NULL for a never-written file */
    free(n->synced);
    n->synced = copy;
    n->synced_len = n->len;
    return 0;
}

static int f_close(tsdb_io *io, int fd) {
    faultfs *fs = FS(io);
    if (!inode_of(fs, fd)) return -1;
    fs->fds[fd] = -1;
    return 0;
}

static int f_rename(tsdb_io *io, const char *from, const char *to) {
    faultfs *fs = FS(io);
    int i = find(fs->cur, fs->ncur, from);
    if (i < 0 || tick(fs) != 0) return -1;
    int ino = fs->cur[i].ino;
    remove_entry(fs->cur, &fs->ncur, from);
    if (set_entry(&fs->cur, &fs->ncur, to, ino) != 0) return -1;
    /* A rename is one atomic directory change: link the new name, unlink the old. Both are
     * queued together and survive or vanish together (see materialize). */
    if (push_op(fs, OP_LINK, to, ino) != 0 || push_op(fs, OP_UNLINK, from, -1) != 0) return -1;
    fs->pending[fs->npending - 2].ino = ino | (1 << 30);  /* mark: first half of a rename */
    return 0;
}

static int f_unlink(tsdb_io *io, const char *path) {
    faultfs *fs = FS(io);
    if (find(fs->cur, fs->ncur, path) < 0 || tick(fs) != 0) return -1;
    remove_entry(fs->cur, &fs->ncur, path);
    return push_op(fs, OP_UNLINK, path, -1);
}

static void apply_op(entry_t **e, int *n, const dirop_t *op) {
    if (op->kind == OP_LINK) set_entry(e, n, op->path, op->ino & ~(1 << 30));
    else remove_entry(*e, n, op->path);
}

static int f_sync_dir(tsdb_io *io, const char *dir) {
    faultfs *fs = FS(io);
    if (tick(fs) != 0) return -1;
    char d[4096];
    int kept = 0;
    for (int i = 0; i < fs->npending; i++) {
        dir_of(fs->pending[i].path, d, sizeof d);
        if (strcmp(d, dir) == 0) {
            apply_op(&fs->dur, &fs->ndur, &fs->pending[i]);
            free(fs->pending[i].path);
        } else {
            fs->pending[kept++] = fs->pending[i];
        }
    }
    fs->npending = kept;
    return 0;
}

static int f_list(tsdb_io *io, const char *dir, tsdb_list_cb cb, void *arg) {
    faultfs *fs = FS(io);
    if (!faultfs_powered(fs)) return -1;
    char d[4096];
    for (int i = 0; i < fs->ncur; i++) {
        dir_of(fs->cur[i].path, d, sizeof d);
        if (strcmp(d, dir) != 0) continue;
        int rc = cb(strrchr(fs->cur[i].path, '/') + 1, arg);
        if (rc != 0) return rc;
    }
    return 0;
}

faultfs *faultfs_new(void) {
    faultfs *fs = calloc(1, sizeof *fs);
    if (!fs) return NULL;
    fs->io = (tsdb_io){fs, f_mkdir, f_open, f_read, f_size, f_append, f_truncate,
                       f_sync, f_close, f_rename, f_unlink, f_sync_dir, f_list};
    return fs;
}

tsdb_io *faultfs_io(faultfs *fs) { return &fs->io; }
uint64_t faultfs_ops(const faultfs *fs) { return fs->ops; }
void faultfs_cut_power_after(faultfs *fs, uint64_t n) { fs->cut_at = n; }
int faultfs_powered(const faultfs *fs) { return !(fs->cut_at && fs->ops >= fs->cut_at); }

void faultfs_free(faultfs *fs) {
    if (!fs) return;
    for (int i = 0; i < fs->ninodes; i++) {
        free(fs->inodes[i].data);
        free(fs->inodes[i].synced);
    }
    for (int i = 0; i < fs->ncur; i++) free(fs->cur[i].path);
    for (int i = 0; i < fs->ndur; i++) free(fs->dur[i].path);
    for (int i = 0; i < fs->npending; i++) free(fs->pending[i].path);
    free(fs->inodes);
    free(fs->cur);
    free(fs->dur);
    free(fs->pending);
    free(fs->fds);
    free(fs);
}

/* The content a file may have after the power cut. Writes it to *out (malloc'd). */
static uint64_t surviving_content(const inode_t *n, uint64_t *rng, uint8_t **out) {
    int appended_only = n->len >= n->synced_len &&
                        (n->synced_len == 0 || memcmp(n->data, n->synced, n->synced_len) == 0);
    uint64_t len;
    const uint8_t *src;
    int zeros = 0;
    if (appended_only) {
        uint64_t extra = n->len - n->synced_len;
        uint64_t keep = extra ? rng_next(rng) % (extra + 1) : 0;
        len = n->synced_len + keep;
        src = n->data;
        /* One time in four, the unsynced part is allocated but its data never written. */
        zeros = keep > 0 && rng_next(rng) % 4 == 0;
    } else if (rng_next(rng) % 2) {
        len = n->len;
        src = n->data;
    } else {
        len = n->synced_len;
        src = n->synced;
    }
    *out = malloc(len ? len : 1);
    if (!*out) return 0;
    if (len) memcpy(*out, src, len);
    if (zeros) memset(*out + n->synced_len, 0, len - n->synced_len);
    return len;
}

int faultfs_materialize(faultfs *fs, const char *dir, const char *out_dir, uint64_t seed) {
    uint64_t rng = seed * 2 + 1;
    /* Directory: the durable entries plus a random prefix of the pending changes in this
     * directory, never splitting a rename in half. */
    entry_t *e = NULL;
    int n = 0;
    for (int i = 0; i < fs->ndur; i++) set_entry(&e, &n, fs->dur[i].path, fs->dur[i].ino);
    char d[4096];
    int mine = 0;
    for (int i = 0; i < fs->npending; i++) {
        dir_of(fs->pending[i].path, d, sizeof d);
        mine += strcmp(d, dir) == 0;
    }
    int apply = mine ? (int)(rng_next(&rng) % (uint64_t)(mine + 1)) : 0;
    for (int i = 0, seen = 0; i < fs->npending && seen < apply; i++) {
        dir_of(fs->pending[i].path, d, sizeof d);
        if (strcmp(d, dir) != 0) continue;
        apply_op(&e, &n, &fs->pending[i]);
        seen++;
        if (fs->pending[i].kind == OP_LINK && (fs->pending[i].ino & (1 << 30)) && i + 1 < fs->npending) {
            apply_op(&e, &n, &fs->pending[++i]);  /* the other half of the rename */
            seen++;
        }
    }
    /* Files: one surviving version of each inode that still has a name. */
    int rc = 0;
    for (int i = 0; i < n && rc == 0; i++) {
        dir_of(e[i].path, d, sizeof d);
        if (strcmp(d, dir) != 0) continue;
        uint8_t *content;
        uint64_t len = surviving_content(&fs->inodes[e[i].ino], &rng, &content);
        char out[4096];
        snprintf(out, sizeof out, "%s/%s", out_dir, strrchr(e[i].path, '/') + 1);
        FILE *f = fopen(out, "wb");
        if (!f || (len && fwrite(content, 1, len, f) != len)) rc = -1;
        if (f && fclose(f) != 0) rc = -1;
        free(content);
    }
    for (int i = 0; i < n; i++) free(e[i].path);
    free(e);
    return rc;
}
