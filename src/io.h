#ifndef TSDB_IO_H
#define TSDB_IO_H

#include <stddef.h>
#include <stdint.h>

/* Every file operation the engine makes goes through this table, so tests can swap the real
 * filesystem for faultfs, which simulates power cuts. All functions return 0 on success and -1
 * on failure, except read, which returns the number of bytes read (0 at end of file) or -1.
 *
 * Durability contract, as on a real disk: appended bytes survive a power cut only after
 * sync(fd); a create, rename or unlink survives only after sync_dir on its directory. */
typedef struct tsdb_io tsdb_io;

typedef int (*tsdb_list_cb)(const char *name, void *arg);

struct tsdb_io {
    void *ctx;
    int (*mkdir)(tsdb_io *io, const char *path);                 /* ok if it exists */
    int (*open)(tsdb_io *io, const char *path, int create, int *fd);
    int64_t (*read)(tsdb_io *io, int fd, void *buf, size_t len, uint64_t off);
    int (*size)(tsdb_io *io, int fd, uint64_t *size);
    int (*append)(tsdb_io *io, int fd, const void *buf, size_t len);
    int (*truncate)(tsdb_io *io, int fd, uint64_t len);
    int (*sync)(tsdb_io *io, int fd);
    int (*close)(tsdb_io *io, int fd);
    int (*rename)(tsdb_io *io, const char *from, const char *to);
    int (*unlink)(tsdb_io *io, const char *path);
    int (*sync_dir)(tsdb_io *io, const char *dir);
    int (*list)(tsdb_io *io, const char *dir, tsdb_list_cb cb, void *arg);
};

/* The real filesystem through POSIX calls (fdatasync for sync, fsync on the directory). */
tsdb_io *tsdb_io_posix(void);

#endif
