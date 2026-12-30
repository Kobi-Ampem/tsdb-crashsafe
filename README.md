# tsdb-crashsafe

An embeddable time-series storage engine in C that keeps every acknowledged write through a
power cut, tested by simulating power cuts tens of thousands of times.

## Why

Edge gateways in Ghana log sensor data through dumsor, the frequent power cuts. A cut in the
middle of a write can corrupt a file or silently lose readings, and a logger that loses data
during an outage loses exactly the data people want to look at. This engine makes one promise
and tests it hard: **once a sync returns, the data survives a power cut.**

## Results

| measure | result |
|---|---|
| power-cut trials, finished engine | **0 failures** in 10,000 fresh trials (5.1 M acknowledged points checked) |
| planted durability bugs (skipped fsync, skipped directory sync, torn tail left in place) | **all caught** |
| storage | **0.90 bytes per point** compacted (SQLite: 23.24 on the same data) |
| durable ingest, sync every 1,000 points | **1.0 M points/s** (SQLite: 0.61 M) |
| one-hour range query (3,600 points) | **170 us** median (SQLite: 252 us) |
| recovery after a crash, 64 MB WAL | **226 ms** (target: under 1 s) |
| durable ingest, sync after every point | 2,100 points/s (SQLite: 2,840, see below) |
| fuzzing | 6 M segment and 0.4 M WAL inputs locally, libFuzzer in CI; two bugs found and fixed |

Measured on a laptop with an NVMe SSD and ext4. Every run, with settings and failures, is in
[`experiments/RESULTS.md`](experiments/RESULTS.md).

## How it works

```
 tsdb_write ─► WAL (append, CRC per record) ─► memtable (sorted, per series)
                                                    │ every flush_points
                                                    ▼
                         segment file: Gorilla-compressed blocks + index + CRCs
                         written to .tmp, synced, renamed, directory synced
                                                    │ more than max_segments
                                                    ▼
                         compaction: merge into one segment covering their WAL generations
```

- **Write-ahead log.** Records are `[length][CRC-32C][type][payload]`. On recovery, replay stops
  at the first record whose length or CRC is wrong and cuts the file there: a torn tail is the
  normal result of a power cut, not corruption.
- **Segments.** Immutable files of compressed blocks (delta-of-delta timestamps and XOR-encoded
  floats, from Facebook's Gorilla paper): about 1 bit per timestamp and 6.4 bits per value for
  sensor data.
- **Durable order.** A segment is renamed into place only after it is synced, and the old WAL is
  deleted only after the segment and the next WAL are durable. Recovery works out the state from
  file names alone: covered segments, covered WALs and temporary files are removed.
- **Last write wins** for the same series and timestamp, across memory, segments and compaction.
- **Fail-stop.** After any I/O error the database refuses writes until reopened, because a
  retried fsync on Linux can report success for data the kernel already dropped
  ([decision 0002](docs/decisions/0002-stop-writing-after-an-io-error.md)).

## How the crash testing works

`kill -9` does not simulate a power cut: the process dies but the page cache survives. Instead,
every file operation goes through an I/O interface, and the tests swap in **faultfs**, an
in-memory filesystem that tracks what has been synced. A power cut after a random operation
keeps synced data, a random prefix of each file's unsynced bytes (sometimes zero-filled), and a
random prefix of unsynced directory changes. The result is written to a real directory and
reopened, and every point is checked against a model: every acknowledged point present with its
acknowledged value or a later one, nothing that was never written, and the recovered database
still works.

The harness proves it can fail: it can plant known durability bugs, and each is caught. Doing
that exposed a blind spot in the harness itself, since fixed.

**Not covered:** disks that acknowledge a flush they never performed, bit rot inside synced
data (CRCs detect it; nothing repairs it), and filesystem behaviour outside the model above.

## What went wrong along the way

Every real bug and failed idea is in [`docs/LOG.md`](docs/LOG.md). The main ones:

- **An out-of-bounds read, found by fuzzing**, but only after fuzz builds skipped checksums:
  with them on, 99.8% of mutated inputs stopped at the first check. A series record with id 0
  read `series[-1]`.
- **A bounds check that could overflow, found by libFuzzer in CI**: a block's offset plus length
  wrapped round 64 bits, so a bad index entry led to a 4 GB allocation. The local mutation driver
  missed it in 1,000,000 inputs.
- **The crash harness had a blind spot**: a planted bug (leaving a torn tail in place) was
  caught 0 times in 300 trials, because the harness never checked writes made after recovery.
- **Recovery missed its target**: 3.0 s for a 64 MB WAL, from 4.4 million read calls. Reading in
  1 MB chunks: 0.14 s.
- **Queries were slower than SQLite** at first: 82% of the time went to sorting data that was
  already sorted. A k-way merge made full scans 7 times faster.
- **Where SQLite still wins**: durable single-point writes. Each fdatasync on a growing file
  also commits its size to the journal (measured: about 2,100 against 4,200 to 4,600 syncs per second on a
  preallocated file). Preallocating the WAL would fix it but would weaken the crash tests, so it
  is left as future work.

## Use it

```bash
make test      # sanitizer build: unit tests, 300 crash trials, short fuzz runs
make           # build/libtsdb.a, build/crashtest, build/tsdbd
make bench     # benchmarks, including the SQLite baseline
build/crashtest --trials 10000          # about 25 s
```

```c
#include "tsdb.h"

tsdb_t *db = tsdb_open("data", NULL);
uint32_t temp;
tsdb_series(db, "node01.temp_c", &temp);
tsdb_write(db, temp, 1700000000000, 24.3);
tsdb_sync(db);                      /* acknowledged: survives a power cut from here on */
tsdb_query(db, temp, from_ms, to_ms, callback, ctx);
tsdb_close(db);
```

`tsdbd` serves a database over a Unix socket with a line protocol (`PUT`, `SYNC`, `QUERY`,
`PING`), so other languages need no bindings. The full contract is in
[`docs/INTERFACE.md`](docs/INTERFACE.md).

## Layout

```
include/tsdb.h     public API
src/               engine: wal, memtable, segment, gorilla, compact, query, db, server, faultfs
tools/             crashtest (power-cut trials), tsdbd (daemon)
tests/             unit and integration tests
fuzz/              fuzz targets and a local mutation driver
bench/             benchmarks and the SQLite baseline
docs/              decisions, engineering log, interface
experiments/       RESULTS.md
```

## Limitations

- One process per database directory (no file locking yet).
- No deletion of single points; only retention by age, applied at compaction.
- Tested on Linux with ext4; other platforms are untested.

## Licence

MIT
