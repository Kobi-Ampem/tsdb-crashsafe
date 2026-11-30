#include <stdlib.h>

#include "bits.h"
#include "test.h"

static uint64_t rng = 88172645463325252ull;
static uint64_t next(void) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
}

int main(void) {
    enum { N = 5000 };
    static int widths[N];
    static uint64_t values[N];
    bitwriter w;
    bw_init(&w);
    uint64_t total = 0;
    for (int i = 0; i < N; i++) {
        widths[i] = (int)(next() % 65);  /* 0 to 64 bits */
        values[i] = widths[i] == 64 ? next() : next() & ((1ull << widths[i]) - 1);
        bw_put(&w, values[i], widths[i]);
        total += (uint64_t)widths[i];
    }
    CHECK(!w.bad && w.nbits == total && bw_bytes(&w) == (total + 7) / 8);

    bitreader r;
    br_init(&r, w.buf, bw_bytes(&w));
    int ok = 1;
    for (int i = 0; i < N; i++) ok &= br_get(&r, widths[i]) == values[i];
    CHECK(ok && !r.bad);

    /* Reading past the end is reported, never performed. */
    uint64_t pad = r.nbits - r.pos;
    CHECK(br_get(&r, (int)pad) == 0 && !r.bad);  /* the zero padding is readable */
    CHECK(br_get(&r, 1) == 0 && r.bad);
    CHECK(br_get(&r, 0) == 0 && r.bad);           /* stays bad */

    /* Known layout: 1, then 0b0101 (4 bits), then 0xAB (8 bits) -> 1010 1101 0101 1000. */
    bitwriter k;
    bw_init(&k);
    bw_put(&k, 1, 1);
    bw_put(&k, 5, 4);
    bw_put(&k, 0xAB, 8);
    CHECK(bw_bytes(&k) == 2 && k.buf[0] == 0xAD && k.buf[1] == 0x58);
    bw_free(&k);
    bw_free(&w);
    return DONE();
}
