#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gorilla.h"
#include "test.h"

static uint64_t rng = 0x2545F4914F6CDD1Dull;
static uint64_t next(void) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
}

static double roundtrip(const double *v, size_t n, int *ok) {
    bitwriter w;
    bw_init(&w);
    gorilla_put_values(&w, v, n);
    double *back = malloc((n ? n : 1) * sizeof *back);
    bitreader r;
    br_init(&r, w.buf, bw_bytes(&w));
    *ok = gorilla_get_values(&r, back, n) == 0 && memcmp(back, v, n * sizeof *v) == 0;  /* bit-exact */
    double bits = n ? (double)w.nbits / (double)n : 0;
    free(back);
    bw_free(&w);
    return bits;
}

int main(void) {
    enum { N = 10000 };
    static double v[N];
    int ok;

    /* A value that never changes: about 1 bit each. */
    for (int i = 0; i < N; i++) v[i] = 21.5;
    double constant = roundtrip(v, N, &ok);
    CHECK(ok && constant < 1.01);

    /* A temperature with 0.1 degree resolution drifting slowly: the realistic case. */
    double t = 24.0;
    for (int i = 0; i < N; i++) {
        if (next() % 10 == 0) t += (next() % 2 ? 0.1 : -0.1);
        v[i] = round(t * 10) / 10;
    }
    double sensor = roundtrip(v, N, &ok);
    CHECK(ok && sensor < 64);

    /* Random doubles: no gain possible, but still exact (and not much bigger than raw). */
    for (int i = 0; i < N; i++) {
        uint64_t u = next();
        memcpy(&v[i], &u, 8);
    }
    double random = roundtrip(v, N, &ok);
    CHECK(ok && random < 64 + 13 + 1);

    /* Awkward values: both zeros, infinities, NaNs with payloads, subnormals, extremes. */
    double odd[] = {0.0, -0.0, INFINITY, -INFINITY, NAN, -NAN, 5e-324, -5e-324, 1.7976931348623157e308,
                    2.2250738585072014e-308, 1.0, 1.0, -1.0};
    uint64_t payload_nan = 0x7FF8000000000ABCull;
    memcpy(&odd[5], &payload_nan, 8);
    roundtrip(odd, sizeof odd / sizeof *odd, &ok);
    CHECK(ok);
    roundtrip(odd, 1, &ok);
    CHECK(ok);
    roundtrip(odd, 0, &ok);
    CHECK(ok);

    /* Truncated stream: reported as corrupt. */
    bitwriter w;
    bw_init(&w);
    gorilla_put_values(&w, odd, 13);
    bitreader r;
    br_init(&r, w.buf, bw_bytes(&w) - 3);
    CHECK(gorilla_get_values(&r, v, 13) == -1);
    bw_free(&w);

    printf("bits per value: constant %.3f, 0.1-step sensor %.2f, random %.2f\n", constant, sensor, random);
    return DONE();
}
