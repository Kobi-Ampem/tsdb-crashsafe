#ifndef TSDB_BITS_H
#define TSDB_BITS_H

#include <stddef.h>
#include <stdint.h>

/* Bit streams, most significant bit first. The reader never reads past its buffer: once a read
 * would go past the end it sets `bad` and returns 0, so a corrupt or truncated block is
 * reported, not overrun. */
typedef struct {
    uint8_t *buf;
    size_t cap;    /* bytes allocated */
    uint64_t nbits;
    int bad;       /* allocation failed */
} bitwriter;

typedef struct {
    const uint8_t *buf;
    uint64_t nbits, pos;
    int bad;       /* read past the end */
} bitreader;

void bw_init(bitwriter *w);
void bw_put(bitwriter *w, uint64_t value, int nbits);  /* low nbits of value, 0 <= nbits <= 64 */
size_t bw_bytes(const bitwriter *w);                   /* bytes used, last one zero-padded */
void bw_free(bitwriter *w);

void br_init(bitreader *r, const uint8_t *buf, size_t nbytes);
uint64_t br_get(bitreader *r, int nbits);

#endif
