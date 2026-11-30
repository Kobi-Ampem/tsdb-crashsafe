#include <stdlib.h>
#include <string.h>

#include "bits.h"

void bw_init(bitwriter *w) { memset(w, 0, sizeof *w); }

void bw_put(bitwriter *w, uint64_t value, int nbits) {
    if (w->bad || nbits == 0) return;
    size_t need = (size_t)((w->nbits + (uint64_t)nbits + 7) / 8);
    if (need > w->cap) {
        size_t cap = w->cap ? w->cap * 2 : 256;
        while (cap < need) cap *= 2;
        uint8_t *grown = realloc(w->buf, cap);
        if (!grown) {
            w->bad = 1;
            return;
        }
        memset(grown + w->cap, 0, cap - w->cap);
        w->buf = grown;
        w->cap = cap;
    }
    for (int i = nbits - 1; i >= 0; i--) {
        if ((value >> i) & 1) w->buf[w->nbits / 8] |= (uint8_t)(0x80 >> (w->nbits % 8));
        w->nbits++;
    }
}

size_t bw_bytes(const bitwriter *w) { return (size_t)((w->nbits + 7) / 8); }

void bw_free(bitwriter *w) {
    free(w->buf);
    memset(w, 0, sizeof *w);
}

void br_init(bitreader *r, const uint8_t *buf, size_t nbytes) {
    r->buf = buf;
    r->nbits = (uint64_t)nbytes * 8;
    r->pos = 0;
    r->bad = 0;
}

uint64_t br_get(bitreader *r, int nbits) {
    if (r->bad || r->pos + (uint64_t)nbits > r->nbits) {
        r->bad = 1;
        return 0;
    }
    uint64_t v = 0;
    for (int i = 0; i < nbits; i++, r->pos++)
        v = (v << 1) | ((r->buf[r->pos / 8] >> (7 - r->pos % 8)) & 1);
    return v;
}
