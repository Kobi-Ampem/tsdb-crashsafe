#ifndef TSDB_FAULTFS_H
#define TSDB_FAULTFS_H

#include <stdint.h>

#include "io.h"

/* faultfs: an in-memory filesystem for testing what survives a power cut.
 *
 * It keeps, for every file, the content as the program sees it and the content as of its last
 * sync, and for every directory the list of creates, renames and unlinks since its last sync.
 * After faultfs_cut_power_after(n), the n-th mutating operation and everything after it fail,
 * as if the machine lost power just before it. faultfs_materialize then writes to a real
 * directory one possible state of the disk after that power cut:
 *   - synced file content survives;
 *   - bytes appended since the last sync survive as a random prefix (possibly none, possibly
 *     all), and sometimes the file is extended with zeros instead (blocks allocated, data never
 *     written);
 *   - a file changed in any other way since its last sync comes back either as it was at that
 *     sync or as it is now;
 *   - directory changes since the directory's last sync survive as a random prefix, in order.
 * Mutating operations: open with create, append, truncate, sync, rename, unlink, sync_dir. */
typedef struct faultfs faultfs;

faultfs *faultfs_new(void);
void faultfs_free(faultfs *fs);
tsdb_io *faultfs_io(faultfs *fs);

uint64_t faultfs_ops(const faultfs *fs);            /* mutating operations so far */
void faultfs_cut_power_after(faultfs *fs, uint64_t n);
int faultfs_powered(const faultfs *fs);

/* Writes the surviving files of directory dir into out_dir (which must exist and be empty),
 * making the random choices with seed. Returns 0 on success. */
int faultfs_materialize(faultfs *fs, const char *dir, const char *out_dir, uint64_t seed);

#endif
