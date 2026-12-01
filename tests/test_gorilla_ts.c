#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "gorilla.h"
#include "test.h"

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint64_t next(void) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
}

/* Round-trips ts and returns the bits used per timestamp after the first. */
static double roundtrip(const int64_t *ts, size_t n, int *ok) {
    bitwriter w;
    bw_init(&w);
    gorilla_put_ts(&w, ts, n);
    int64_t *back = malloc((n ? n : 1) * sizeof *back);
    bitreader r;
    br_init(&r, w.buf, bw_bytes(&w));
    *ok = gorilla_get_ts(&r, back, n) == 0;
    for (size_t i = 0; i < n; i++) *ok &= back[i] == ts[i];
    double bits = n > 1 ? (double)(w.nbits - 64) / (double)(n - 1) : 0;
    free(back);
    bw_free(&w);
    return bits;
}

int main(void) {
    enum { N = 10000 };
    static int64_t ts[N];
    int ok;

    /* A sensor every second, timestamps in milliseconds: 1 bit per point. */
    for (int i = 0; i < N; i++) ts[i] = 1700000000000 + (int64_t)i * 1000;
    double regular = roundtrip(ts, N, &ok);
    CHECK(ok);
    CHECK(regular < 1.01);

    /* The same with up to +-20 ms of jitter: the 7-bit bucket, 9 bits per point at most. */
    for (int i = 0; i < N; i++) ts[i] = 1700000000000 + (int64_t)i * 1000 + (int64_t)(next() % 41) - 20;
    double jitter = roundtrip(ts, N, &ok);
    CHECK(ok && jitter <= 9.0);

    /* Irregular gaps, including some huge ones: every bucket and the 64-bit escape. */
    ts[0] = -5000000000000;
    for (int i = 1; i < N; i++) {
        uint64_t kind = next() % 4;
        int64_t gap = kind == 0 ? 1 : kind == 1 ? (int64_t)(next() % 3000) + 1
                    : kind == 2 ? (int64_t)(next() % 100000) + 1 : (int64_t)(next() % 10000000000000ll) + 1;
        ts[i] = ts[i - 1] + gap;
    }
    roundtrip(ts, N, &ok);
    CHECK(ok);

    /* Extremes of int64 and tiny inputs. */
    int64_t ext[] = {INT64_MIN, INT64_MIN + 1, -1, 0, 1, INT64_MAX - 1, INT64_MAX};
    roundtrip(ext, 7, &ok);
    CHECK(ok);
    roundtrip(ext, 1, &ok);
    CHECK(ok);
    roundtrip(ext, 0, &ok);
    CHECK(ok);

    /* Truncated stream: reported as corrupt. */
    bitwriter w;
    bw_init(&w);
    gorilla_put_ts(&w, ts, 100);
    bitreader r;
    br_init(&r, w.buf, bw_bytes(&w) / 2);
    CHECK(gorilla_get_ts(&r, ts, 100) == -1);
    bw_free(&w);

    printf("bits per timestamp: regular %.3f, jittered %.2f\n", regular, jitter);
    return DONE();
}
