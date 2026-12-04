#define _DEFAULT_SOURCE
#include <dirent.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "faultfs.h"
#include "server.h"
#include "test.h"

static int says(tsdb_t *db, const char *line, const char *expect) {
    reply_t out = {0};
    server_handle(db, line, &out);
    int ok = out.buf && strcmp(out.buf, expect) == 0;
    if (!ok) fprintf(stderr, "  %s -> %s (wanted %s)", line, out.buf ? out.buf : "(nothing)", expect);
    free(out.buf);
    return ok;
}

static volatile int stop;
static void on_term(int sig) {
    (void)sig;
    stop = 1;
}

/* Sends text and reads until the reply ends with `until`. */
static void talk(int fd, const char *text, const char *until, char *got, size_t cap) {
    if (text && *text) CHECK(write(fd, text, strlen(text)) == (ssize_t)strlen(text));
    size_t n = 0;
    got[0] = '\0';
    while (n < cap - 1) {
        ssize_t r = read(fd, got + n, cap - 1 - n);
        if (r <= 0) break;
        n += (size_t)r;
        got[n] = '\0';
        size_t u = strlen(until);
        if (n >= u && strcmp(got + n - u, until) == 0) break;
    }
}

int main(void) {
    char dir[] = "/tmp/tsdb-srv-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    tsdb_t *db = tsdb_open(dir, NULL);

    /* The protocol, in process. */
    CHECK(says(db, "PING", "PONG\n"));
    CHECK(says(db, "PUT node01.temp_c 1700000000000 21.5", "OK\n"));
    CHECK(says(db, "PUT node01.temp_c 1700000001000 0.1", "OK\n"));
    CHECK(says(db, "PUT node01.temp_c 1700000000000 22.25", "OK\n"));  /* last write wins */
    CHECK(says(db, "QUERY node01.temp_c 0 1800000000000",
               "1700000000000 22.25\n1700000001000 0.10000000000000001\nEND\n"));
    CHECK(says(db, "QUERY node01.temp_c 5 4", "ERR invalid\n"));
    CHECK(says(db, "QUERY nothing.here 0 10", "END\n"));
    CHECK(says(db, "PUT node01.temp_c 12x 1", "ERR bad number\n"));
    CHECK(says(db, "PUT node01.temp_c 1 abc", "ERR bad number\n"));
    CHECK(says(db, "PUT node01.temp_c 1", "ERR unknown command\n"));
    CHECK(says(db, "PUT a 1 2 3", "ERR unknown command\n"));
    CHECK(says(db, "DROP TABLE", "ERR unknown command\n"));
    CHECK(says(db, "", "ERR unknown command\n"));
    CHECK(says(db, "SYNC", "OK\n"));
    tsdb_close(db);

    /* After an I/O error the handler reports that the database has stopped. */
    {
        faultfs *fs = faultfs_new();
        tsdb_options fopt = {.io = faultfs_io(fs)};
        tsdb_t *fdb = tsdb_open("/db", &fopt);
        reply_t out = {0};
        CHECK(server_handle(fdb, "PUT a 1 1", &out) == 0);
        faultfs_cut_power_after(fs, faultfs_ops(fs) + 1);
        CHECK(server_handle(fdb, "SYNC", &out) == 1);
        CHECK(server_handle(fdb, "PUT a 2 2", &out) == 1);  /* refused: failed */
        CHECK(strstr(out.buf, "ERR io\nERR failed") != NULL);
        CHECK(server_handle(fdb, "PING", &out) == 0);
        free(out.buf);
        tsdb_close(fdb);
        faultfs_free(fs);
    }

    /* End to end: the server loop in a child process, on a real socket. */
    char sock[256];
    snprintf(sock, sizeof sock, "%s/tsdbd.sock", dir);
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    strcpy(addr.sun_path, sock);
    int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(bind(lfd, (struct sockaddr *)&addr, sizeof addr) == 0 && listen(lfd, 4) == 0);
    pid_t pid = fork();
    if (pid == 0) {
        struct sigaction sa = {.sa_handler = on_term};
        sigaction(SIGTERM, &sa, NULL);
        tsdb_t *child_db = tsdb_open(dir, NULL);
        int rc = server_run(child_db, lfd, &stop, 50);
        rc |= tsdb_close(child_db);
        _exit(rc ? 1 : 0);
    }
    close(lfd);
    int c = socket(AF_UNIX, SOCK_STREAM, 0);
    CHECK(connect(c, (struct sockaddr *)&addr, sizeof addr) == 0);
    char got[4096];
    talk(c, "PING\n", "\n", got, sizeof got);
    CHECK(strcmp(got, "PONG\n") == 0);
    /* A command split across two writes, then two commands in one write. */
    talk(c, "PUT node02.level_mm 5 1", "", got, 1);
    CHECK(write(c, "23.5\nPUT node02.level_mm 6 -0.5\n", 32) == 32);
    talk(c, NULL, "OK\nOK\n", got, sizeof got);
    CHECK(strcmp(got, "OK\nOK\n") == 0);
    /* An over-long line is refused and the connection keeps working. */
    char longline[2000];
    memset(longline, 'x', sizeof longline - 1);
    longline[sizeof longline - 1] = '\n';
    CHECK(write(c, longline, sizeof longline) == (ssize_t)sizeof longline);
    talk(c, "PING\n", "PONG\n", got, sizeof got);
    CHECK(strcmp(got, "ERR line too long\nPONG\n") == 0);
    /* A value survives the text round trip bit for bit. */
    talk(c, "PUT node02.level_mm 7 0.30000000000000004\n", "OK\n", got, sizeof got);
    talk(c, "QUERY node02.level_mm 5 7\n", "END\n", got, sizeof got);
    CHECK(strcmp(got, "5 123.5\n6 -0.5\n7 0.30000000000000004\nEND\n") == 0);
    close(c);
    usleep(150000);  /* longer than --sync-ms: the periodic sync has run */
    kill(pid, SIGTERM);
    int status;
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    /* The data written through the daemon is on disk. */
    db = tsdb_open(dir, NULL);
    CHECK(db != NULL);
    CHECK(says(db, "QUERY node02.level_mm 0 10", "5 123.5\n6 -0.5\n7 0.30000000000000004\nEND\n"));
    tsdb_close(db);

    DIR *d = opendir(dir);
    struct dirent *e;
    char p[512];
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        unlink(p);
    }
    closedir(d);
    rmdir(dir);
    return DONE();
}
