#include <errno.h>
#include <inttypes.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "server.h"

#define MAX_LINE 512
#define MAX_CLIENTS 64

static int reply(reply_t *out, const char *fmt, ...) {
    va_list ap;
    for (;;) {
        va_start(ap, fmt);
        int n = vsnprintf(out->buf + out->len, out->cap - out->len, fmt, ap);
        va_end(ap);
        if (n < 0) return -1;
        if (out->len + (size_t)n < out->cap) {
            out->len += (size_t)n;
            return 0;
        }
        size_t cap = out->cap ? out->cap * 2 : 256;
        while (cap <= out->len + (size_t)n) cap *= 2;
        char *g = realloc(out->buf, cap);
        if (!g) return -1;
        out->buf = g;
        out->cap = cap;
    }
}

static int parse_i64(const char *s, int64_t *v) {
    char *end;
    errno = 0;
    long long x = strtoll(s, &end, 10);
    if (errno || end == s || *end) return -1;
    *v = (int64_t)x;
    return 0;
}

static int send_point(int64_t ts, double v, void *ctx) {
    return reply(ctx, "%" PRId64 " %.17g\n", ts, v);
}

static const char *why(int rc) {
    switch (rc) {
    case TSDB_EIO: return "io";
    case TSDB_EINVAL: return "invalid";
    case TSDB_ENOMEM: return "memory";
    case TSDB_EFAILED: return "failed (database stopped after an I/O error)";
    default: return "unknown";
    }
}

static int stopped(int rc) { return rc == TSDB_EIO || rc == TSDB_EFAILED; }

/* The reply, then 1 if the database has stopped. */
static int answer(reply_t *out, int rc, const char *ok) {
    int r = rc == TSDB_OK ? reply(out, "%s", ok) : reply(out, "ERR %s\n", why(rc));
    return r != 0 ? -1 : stopped(rc);
}

int server_handle(tsdb_t *db, const char *line, reply_t *out) {
    char cmd[16], a[300], b[32], c[32], extra[2];
    int n = sscanf(line, "%15s %299s %31s %31s %1s", cmd, a, b, c, extra);
    if (n >= 1 && !strcmp(cmd, "PING") && n == 1) return reply(out, "PONG\n");
    if (n >= 1 && !strcmp(cmd, "SYNC") && n == 1) {
        return answer(out, tsdb_sync(db), "OK\n");
    }
    if (n == 4 && !strcmp(cmd, "PUT")) {
        int64_t ts;
        char *end;
        double v = strtod(c, &end);
        if (parse_i64(b, &ts) != 0 || end == c || *end) return reply(out, "ERR bad number\n");
        uint32_t id;
        int rc = tsdb_series(db, a, &id);
        if (rc == TSDB_OK) rc = tsdb_write(db, id, ts, v);
        return answer(out, rc, "OK\n");
    }
    if (n == 4 && !strcmp(cmd, "QUERY")) {
        int64_t from, to;
        if (parse_i64(b, &from) != 0 || parse_i64(c, &to) != 0) return reply(out, "ERR bad number\n");
        uint32_t id;
        int rc = tsdb_series(db, a, &id);
        if (rc == TSDB_OK) rc = tsdb_query(db, id, from, to, send_point, out);
        return answer(out, rc, "END\n");
    }
    return reply(out, "ERR unknown command\n");
}

typedef struct {
    int fd;
    char in[MAX_LINE + 1];
    size_t in_len;
    int discarding;  /* inside a line that was too long */
} client_t;

static int write_all(int fd, const char *p, size_t n) {
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return -1;
        p += w;
        n -= (size_t)w;
    }
    return 0;
}

static double now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

/* Reads what the client sent and answers every complete line. Returns -1 to drop the client,
 * 1 if the database has stopped. */
static int serve_client(tsdb_t *db, client_t *c, int *dirty) {
    char tmp[4096];
    ssize_t r = read(c->fd, tmp, sizeof tmp);
    if (r <= 0) return -1;
    reply_t out = {0};
    int rc = 0;
    for (ssize_t i = 0; i < r && rc == 0; i++) {
        if (tmp[i] == '\n') {
            if (c->discarding) {
                rc = reply(&out, "ERR line too long\n");
                c->discarding = 0;
            } else {
                c->in[c->in_len] = '\0';
                if (!strncmp(c->in, "PUT", 3)) *dirty = 1;
                if (!strncmp(c->in, "SYNC", 4)) *dirty = 0;
                rc = server_handle(db, c->in, &out);
            }
            c->in_len = 0;
        } else if (!c->discarding) {
            if (c->in_len == MAX_LINE) c->discarding = 1;
            else c->in[c->in_len++] = tmp[i];
        }
    }
    if (rc >= 0 && out.len && write_all(c->fd, out.buf, out.len) != 0) rc = rc ? rc : -1;
    free(out.buf);
    return rc;
}

int server_run(tsdb_t *db, int listen_fd, volatile int *stop, int sync_ms) {
    client_t clients[MAX_CLIENTS];
    int nclients = 0, dirty = 0;
    double last_sync = now_ms();
    while (!*stop) {
        struct pollfd pfd[MAX_CLIENTS + 1];
        pfd[0] = (struct pollfd){listen_fd, POLLIN, 0};
        for (int i = 0; i < nclients; i++) pfd[i + 1] = (struct pollfd){clients[i].fd, POLLIN, 0};
        int ready = poll(pfd, (nfds_t)nclients + 1, 100);
        if (ready < 0 && errno != EINTR) return -1;
        if (ready > 0 && (pfd[0].revents & POLLIN)) {
            int fd = accept(listen_fd, NULL, NULL);
            if (fd >= 0 && nclients < MAX_CLIENTS) clients[nclients++] = (client_t){.fd = fd};
            else if (fd >= 0) close(fd);
        }
        for (int i = nclients - 1; ready > 0 && i >= 0; i--) {
            if (!(pfd[i + 1].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            int rc = serve_client(db, &clients[i], &dirty);
            if (rc == 1) {  /* the database stopped after an I/O error: exit, do not limp on */
                for (int k = 0; k < nclients; k++) close(clients[k].fd);
                return -1;
            }
            if (rc != 0) {
                close(clients[i].fd);
                clients[i] = clients[--nclients];
            }
        }
        if (sync_ms > 0 && dirty && now_ms() - last_sync >= sync_ms) {
            if (tsdb_sync(db) != TSDB_OK) return -1;
            dirty = 0;
            last_sync = now_ms();
        }
    }
    for (int i = 0; i < nclients; i++) close(clients[i].fd);
    return 0;
}
