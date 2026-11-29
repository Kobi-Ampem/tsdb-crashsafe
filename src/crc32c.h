#ifndef TSDB_CRC32C_H
#define TSDB_CRC32C_H

#include <stddef.h>
#include <stdint.h>

/* CRC-32C (Castagnoli), the checksum used by iSCSI, ext4 metadata and LevelDB.
 * Start with crc = 0; feeding data in pieces gives the same result as one call. */
uint32_t crc32c(uint32_t crc, const void *data, size_t len);

#endif
