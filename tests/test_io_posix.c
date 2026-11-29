#define _DEFAULT_SOURCE  /* mkdtemp */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "io.h"
#include "test.h"

static int count_cb(const char *name, void *arg) {
    (void)name;
    (*(int *)arg)++;
    return 0;
}

int main(void) {
    tsdb_io *io = tsdb_io_posix();
    char dir[] = "/tmp/tsdb-test-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    CHECK(io->mkdir(io, dir) == 0);  /* already exists: still fine */

    char a[256], b[256];
    snprintf(a, sizeof a, "%s/a", dir);
    snprintf(b, sizeof b, "%s/b", dir);

    int fd;
    CHECK(io->open(io, a, 0, &fd) == -1);  /* no create flag, no file */
    CHECK(io->open(io, a, 1, &fd) == 0);
    CHECK(io->append(io, fd, "hello ", 6) == 0);
    CHECK(io->append(io, fd, "world", 5) == 0);
    CHECK(io->sync(io, fd) == 0);

    uint64_t size = 0;
    CHECK(io->size(io, fd, &size) == 0 && size == 11);
    char buf[32] = {0};
    CHECK(io->read(io, fd, buf, 5, 6) == 5 && memcmp(buf, "world", 5) == 0);
    CHECK(io->read(io, fd, buf, 32, 0) == 11);  /* short read at end of file */
    CHECK(io->read(io, fd, buf, 4, 11) == 0);

    CHECK(io->truncate(io, fd, 5) == 0);
    CHECK(io->size(io, fd, &size) == 0 && size == 5);
    CHECK(io->append(io, fd, "!", 1) == 0);  /* appends go to the new end */
    CHECK(io->read(io, fd, buf, 6, 0) == 6 && memcmp(buf, "hello!", 6) == 0);
    CHECK(io->close(io, fd) == 0);

    CHECK(io->rename(io, a, b) == 0);
    CHECK(io->sync_dir(io, dir) == 0);
    int n = 0;
    CHECK(io->list(io, dir, count_cb, &n) == 0 && n == 1);
    CHECK(io->unlink(io, b) == 0);
    n = 0;
    CHECK(io->list(io, dir, count_cb, &n) == 0 && n == 0);
    rmdir(dir);
    return DONE();
}
