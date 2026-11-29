#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "io.h"

static int p_mkdir(tsdb_io *io, const char *path) {
    (void)io;
    return (mkdir(path, 0755) == 0 || errno == EEXIST) ? 0 : -1;
}

static int p_open(tsdb_io *io, const char *path, int create, int *fd) {
    (void)io;
    *fd = open(path, O_RDWR | O_APPEND | (create ? O_CREAT : 0), 0644);
    return *fd < 0 ? -1 : 0;
}

static int64_t p_read(tsdb_io *io, int fd, void *buf, size_t len, uint64_t off) {
    (void)io;
    size_t done = 0;
    while (done < len) {
        ssize_t n = pread(fd, (char *)buf + done, len - done, (off_t)(off + done));
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return -1;
        if (n == 0) break;
        done += (size_t)n;
    }
    return (int64_t)done;
}

static int p_size(tsdb_io *io, int fd, uint64_t *size) {
    (void)io;
    struct stat st;
    if (fstat(fd, &st) != 0) return -1;
    *size = (uint64_t)st.st_size;
    return 0;
}

static int p_append(tsdb_io *io, int fd, const void *buf, size_t len) {
    (void)io;
    const char *p = buf;
    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static int p_truncate(tsdb_io *io, int fd, uint64_t len) {
    (void)io;
    return ftruncate(fd, (off_t)len);
}

static int p_sync(tsdb_io *io, int fd) {
    (void)io;
    return fdatasync(fd);
}

static int p_close(tsdb_io *io, int fd) {
    (void)io;
    return close(fd);
}

static int p_rename(tsdb_io *io, const char *from, const char *to) {
    (void)io;
    return rename(from, to);
}

static int p_unlink(tsdb_io *io, const char *path) {
    (void)io;
    return unlink(path);
}

static int p_sync_dir(tsdb_io *io, const char *dir) {
    (void)io;
    int fd = open(dir, O_RDONLY | O_DIRECTORY);
    if (fd < 0) return -1;
    int rc = fsync(fd);
    close(fd);
    return rc;
}

static int p_list(tsdb_io *io, const char *dir, tsdb_list_cb cb, void *arg) {
    (void)io;
    DIR *d = opendir(dir);
    if (!d) return -1;
    struct dirent *e;
    int rc = 0;
    while (rc == 0 && (e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        rc = cb(e->d_name, arg);
    }
    closedir(d);
    return rc;
}

static tsdb_io posix_io = {
    NULL, p_mkdir, p_open, p_read, p_size, p_append, p_truncate,
    p_sync, p_close, p_rename, p_unlink, p_sync_dir, p_list,
};

tsdb_io *tsdb_io_posix(void) { return &posix_io; }
