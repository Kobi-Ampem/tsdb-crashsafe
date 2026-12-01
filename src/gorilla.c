#include "gorilla.h"

/* Delta-of-delta buckets: prefix bits, prefix length, value bits. A value v in a bucket of
 * b bits is stored as v + (2^(b-1) - 1), covering -(2^(b-1) - 1) to 2^(b-1). */
static const struct {
    uint64_t prefix;
    int prefix_bits, value_bits;
} bucket[] = {{0x2, 2, 7}, {0x6, 3, 9}, {0xE, 4, 12}};

void gorilla_put_ts(bitwriter *w, const int64_t *ts, size_t n) {
    if (n == 0) return;
    bw_put(w, (uint64_t)ts[0], 64);
    uint64_t prev_delta = 0;
    for (size_t i = 1; i < n; i++) {
        /* Unsigned arithmetic wraps instead of overflowing, and the decoder wraps the same way. */
        uint64_t delta = (uint64_t)ts[i] - (uint64_t)ts[i - 1];
        int64_t dod = (int64_t)(delta - prev_delta);
        prev_delta = delta;
        if (dod == 0) {
            bw_put(w, 0, 1);
            continue;
        }
        int done = 0;
        for (int b = 0; b < 3 && !done; b++) {
            int64_t lo = -((1ll << (bucket[b].value_bits - 1)) - 1), hi = 1ll << (bucket[b].value_bits - 1);
            if (dod >= lo && dod <= hi) {
                bw_put(w, bucket[b].prefix, bucket[b].prefix_bits);
                bw_put(w, (uint64_t)(dod - lo), bucket[b].value_bits);
                done = 1;
            }
        }
        if (!done) {
            bw_put(w, 0xF, 4);
            bw_put(w, (uint64_t)dod, 64);
        }
    }
}

int gorilla_get_ts(bitreader *r, int64_t *ts, size_t n) {
    if (n == 0) return 0;
    ts[0] = (int64_t)br_get(r, 64);
    uint64_t prev_delta = 0;
    for (size_t i = 1; i < n; i++) {
        int ones = 0;
        while (ones < 4 && br_get(r, 1)) ones++;
        uint64_t dod;
        if (ones == 0) {
            dod = 0;
        } else if (ones < 4) {
            int bits = bucket[ones - 1].value_bits;
            int64_t lo = -((1ll << (bits - 1)) - 1);
            dod = (uint64_t)((int64_t)br_get(r, bits) + lo);
        } else {
            dod = br_get(r, 64);
        }
        prev_delta += dod;
        ts[i] = (int64_t)((uint64_t)ts[i - 1] + prev_delta);
        if (r->bad) return -1;
    }
    return r->bad ? -1 : 0;
}

#include <string.h>

static uint64_t bits_of(double d) {
    uint64_t u;
    memcpy(&u, &d, 8);
    return u;
}

static double double_of(uint64_t u) {
    double d;
    memcpy(&d, &u, 8);
    return d;
}

static int clz64(uint64_t x) { return x ? __builtin_clzll(x) : 64; }
static int ctz64(uint64_t x) { return x ? __builtin_ctzll(x) : 64; }

void gorilla_put_values(bitwriter *w, const double *v, size_t n) {
    if (n == 0) return;
    uint64_t prev = bits_of(v[0]);
    bw_put(w, prev, 64);
    int lead = -1, trail = 0;  /* the previous run of differing bits; -1 means none yet */
    for (size_t i = 1; i < n; i++) {
        uint64_t cur = bits_of(v[i]), x = cur ^ prev;
        prev = cur;
        if (x == 0) {
            bw_put(w, 0, 1);
            continue;
        }
        int l = clz64(x), t = ctz64(x);
        if (l > 31) l = 31;  /* leading zeros are stored in 5 bits */
        if (lead >= 0 && l >= lead && t >= trail) {
            /* The differing bits fit inside the previous run: reuse its position. */
            int len = 64 - lead - trail;
            bw_put(w, 0x2, 2);
            bw_put(w, x >> trail, len);
        } else {
            int len = 64 - l - t;  /* 1 to 64; stored as len - 1 in 6 bits */
            bw_put(w, 0x3, 2);
            bw_put(w, (uint64_t)l, 5);
            bw_put(w, (uint64_t)(len - 1), 6);
            bw_put(w, x >> t, len);
            lead = l;
            trail = t;
        }
    }
}

int gorilla_get_values(bitreader *r, double *v, size_t n) {
    if (n == 0) return 0;
    uint64_t prev = br_get(r, 64);
    v[0] = double_of(prev);
    int lead = -1, trail = 0;
    for (size_t i = 1; i < n; i++) {
        if (br_get(r, 1) == 0) {
            v[i] = double_of(prev);
            continue;
        }
        uint64_t x;
        if (br_get(r, 1) == 0) {
            if (lead < 0) return -1;  /* "reuse the previous run" with no previous run */
            x = br_get(r, 64 - lead - trail) << trail;
        } else {
            int l = (int)br_get(r, 5), len = (int)br_get(r, 6) + 1;
            if (l + len > 64) return -1;
            int t = 64 - l - len;
            x = br_get(r, len) << t;
            lead = l;
            trail = t;
        }
        if (r->bad) return -1;
        prev ^= x;
        v[i] = double_of(prev);
    }
    return r->bad ? -1 : 0;
}
