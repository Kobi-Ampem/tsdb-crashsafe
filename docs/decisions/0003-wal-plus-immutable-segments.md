# 0003: a write-ahead log plus immutable compressed segments

Date: 24 Nov 2026

## Context

Sensor data arrives as small appends, mostly in time order, and is read back as time ranges per
series. The device has little memory and storage, and power cuts are frequent.

## Options

1. **A B-tree updated in place** (what SQLite does), with a journal for crash safety.
2. **One append-only log** that is also the store, scanned or indexed for queries.
3. **A write-ahead log plus immutable, compressed segment files**, merged by compaction (the
   log-structured design of LevelDB, RocksDB and most time-series databases, kept small).

## Choice

Option 3.

## Why

- Every durable change is either an append to the WAL or a whole new file that is renamed into
  place. Nothing is ever modified in place, so a power cut can only damage the tail of the WAL
  (cut off on recovery) or leave a temporary file (deleted on recovery). That small set of cases
  is what makes exhaustive crash testing possible.
- Segments hold a series' points together and sorted, so Gorilla compression works well:
  0.90 bytes per point against 23.24 for SQLite on the same data, which matters on an SD card.
- Generation numbers on WAL files and segment ranges make recovery a pure function of the file
  names on disk, with no separate manifest to keep consistent.

## Trade-off accepted

- Writes are written twice (WAL, then segment) and compaction rewrites data again.
- Recovery replays the WAL since the last flush: 226 ms for 64 MB on the development laptop,
  bounded by the flush size.
- Queries merge up to `max_segments` + 1 sources. Deletion of individual points is not
  supported, only retention by age.
