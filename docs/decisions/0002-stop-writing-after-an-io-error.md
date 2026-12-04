# 0002: stop accepting writes after any I/O error

Date: 24 Nov 2026

## Context

A write or sync can fail: disk full, a dying SD card, a USB disk pulled out. The question is
what the engine does next.

## Options

1. **Retry** the failed operation, then carry on.
2. **Report the error** for that call and carry on with the next one.
3. **Fail-stop**: report the error, mark the database failed, and refuse every later write
   until it is reopened, which runs recovery from what is actually on disk.

## Choice

Option 3. Every I/O error sets `db->failed`; later calls return `TSDB_EFAILED`.

## Why

- On Linux, when `fsync` fails, the kernel may already have dropped the dirty pages it could not
  write and marked them clean. A retried `fsync` then succeeds while the data is gone.
  PostgreSQL relied on retrying for years; the 2018 "fsyncgate" discussion showed it could lose
  data that way, and it now treats a failed fsync as fatal and recovers from its log.
- After a failed append, the WAL may hold a partial record. Writing more after it would put good
  records behind a damaged one, which the next recovery would stop at and drop. The crash
  harness's planted "skip-truncate" bug shows exactly this failure.
- Reopening runs the same recovery as after a power cut, which is the path the crash trials
  test thousands of times. One well-tested path beats a rarely exercised retry path.

## Trade-off accepted

A transient error (a brief USB hiccup) takes the database offline until the application
reopens it. The application must handle `TSDB_EFAILED` by reopening; `tsdbd` replies with the
error and then exits with status 1, so a supervisor (systemd, for example) restarts it and the
restart runs recovery.
