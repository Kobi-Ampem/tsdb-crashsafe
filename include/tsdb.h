/* tsdb-crashsafe: an embeddable time-series store that keeps every acknowledged write through
 * a power cut. */
#ifndef TSDB_H
#define TSDB_H

#define TSDB_VERSION "0.1.0"

const char *tsdb_version(void);

#endif
