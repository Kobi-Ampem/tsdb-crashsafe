#ifndef TSDB_GORILLA_H
#define TSDB_GORILLA_H

#include <stddef.h>
#include <stdint.h>

#include "bits.h"

/* Compression from Pelkonen et al., "Gorilla: A Fast, Scalable, In-Memory Time Series
 * Database" (VLDB 2015), with 64-bit escapes so any timestamps and values round-trip exactly.
 *
 * Timestamps: the first is stored whole; after that, the change in the gap between points
 * (delta of delta) goes into the smallest of five buckets: 1 bit when the gap is unchanged,
 * up to 68 bits for anything else. Decoders return 0, or -1 if the stream is corrupt. */
void gorilla_put_ts(bitwriter *w, const int64_t *ts, size_t n);
int gorilla_get_ts(bitreader *r, int64_t *ts, size_t n);

/* Values: each double is XORed with the previous one. An identical value costs 1 bit. Other
 * values store only the run of bits that differ: reusing the previous run's position (2 bits
 * plus the run) when it fits, else 5 bits of leading zeros, 6 bits of run length and the run.
 * Bit-exact for every double, NaN payloads and -0.0 included. */
void gorilla_put_values(bitwriter *w, const double *v, size_t n);
int gorilla_get_values(bitreader *r, double *v, size_t n);

#endif
