#ifndef TSDB_CRC32C_H
#define TSDB_CRC32C_H

#include <stddef.h>
#include <stdint.h>

/* CRC-32C (Castagnoli), the checksum used by iSCSI, ext4 metadata and LevelDB.
 * Start with crc = 0; feeding data in pieces gives the same result as one call. */
uint32_t crc32c(uint32_t crc, const void *data, size_t len);

/* Fuzz builds skip checksum verification, so the fuzzer can reach the parsers behind the
 * checksums (the libFuzzer and OSS-Fuzz convention). Never defined in a normal build. */
#ifdef FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION
#define CRC_MATCHES(computed, stored) ((void)(computed), (void)(stored), 1)
#else
#define CRC_MATCHES(computed, stored) ((computed) == (stored))
#endif

#endif
