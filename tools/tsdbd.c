/* tsdbd: serves a tsdb database over a Unix socket with a text protocol (see src/server.h).
 *
 *     tsdbd <database dir> <socket path> [--sync-ms N] [--sync-every-write]
 *
 * --sync-ms N syncs at least every N ms while writes are pending, so an acknowledged PUT is
 * durable within N ms even if the client never sends SYNC. SIGINT or SIGTERM syncs and exits. */
#define _DEFAULT_SOURCE
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include "server.h"

static volatile int stop;
static void on_signal(int sig) {
    (void)sig;
    stop = 1;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: tsdbd <database dir> <socket path> [--sync-ms N] [--sync-every-write]\n");
        return 2;
    }
    tsdb_options opt = {0};
    int sync_ms = 0;
    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "--sync-ms") && i + 1 < argc) sync_ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--sync-every-write")) opt.sync_mode = TSDB_SYNC_EVERY_WRITE;
    }
    tsdb_t *db = tsdb_open(argv[1], &opt);
    if (!db) {
        fprintf(stderr, "tsdbd: cannot open %s\n", argv[1]);
        return 1;
    }
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    if (strlen(argv[2]) >= sizeof addr.sun_path) return 2;
    strcpy(addr.sun_path, argv[2]);
    unlink(argv[2]);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0 || bind(fd, (struct sockaddr *)&addr, sizeof addr) != 0 || listen(fd, 16) != 0) {
        perror("tsdbd: socket");
        return 1;
    }
    struct sigaction sa = {.sa_handler = on_signal};
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    fprintf(stderr, "tsdbd: serving %s on %s\n", argv[1], argv[2]);
    int rc = server_run(db, fd, &stop, sync_ms);
    close(fd);
    unlink(argv[2]);
    if (tsdb_close(db) != TSDB_OK) rc = -1;
    return rc == 0 ? 0 : 1;
}
