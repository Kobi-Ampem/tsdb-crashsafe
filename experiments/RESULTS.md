# Experiment results

Every run with its settings and results, failures included, newest last.

## 2026-11-24: first crash trials (WAL only), and planted bugs

- **Command.** `make build/crashtest && build/crashtest --trials 2000 --seed 100000`, then the
  same with `--plant skip-sync`, `--plant skip-dir-sync` and `--plant skip-truncate`.
- **Engine state.** WAL plus in-memory table only (no segments yet). Workloads: 200 to 2,000
  steps, 4 series, 4% syncs, 0.5% clean close-and-reopen, 3% late or overwriting points, a
  quarter of trials in sync-every-write mode. One power cut per trial at a random I/O operation.

| build | trials failed | acknowledged points checked | trials with a torn WAL tail | time |
|---|---|---|---|---|
| engine as written | **0 / 2000** | 976,782 | 892 | 12.2 s |
| planted: file syncs do nothing | 1878 / 2000 | (stops at first failure) | 1823 | 4.5 s |
| planted: directory syncs do nothing | 965 / 2000 | | 445 | 6.4 s |
| planted: torn tail not truncated | 892 / 2000 | | 892 | 13.0 s |

Failure reasons with planted bugs: skip-sync, 1,411 "acknowledged point missing" and 467 "older
than the acknowledged value"; skip-dir-sync, 965 "acknowledged point missing"; skip-truncate,
892 "write after recovery lost on reopen".

**Reading.**
- The engine kept every acknowledged write through 2,000 random power cuts.
- Each planted bug is caught. Skip-truncate fails exactly in the 892 trials that had a torn tail
  to leave, which is the only time that bug can matter. The 122 skip-sync trials that passed had
  nothing acknowledged before the cut, or the random tear happened to keep every unsynced byte.
- Skip-dir-sync fails about half the time because the WAL file's creation is then never made
  durable: it is the one pending directory change, and faultfs keeps a random prefix of pending
  changes (none or this one), so in about half the trials the whole log file is gone.
- About 6 ms per trial, so 10,000 trials take about a minute.

## 2026-11-24: crash trials across flushes to segments

- **Command.** `build/crashtest --trials 2000 --seed 100000`, and with each `--plant`.
- **Change.** Half the trials now flush to a segment every 50 to 450 points, so power cuts land
  inside flushes (segment write, rename, new WAL, old WAL deleted) and recovery has to combine
  segments and WALs. Engine as of "feat(flush)".

| build | trials failed | acknowledged points checked | trials recovered with segments | time |
|---|---|---|---|---|
| engine as written | **0 / 2000** | 1,001,305 | 655 | 9.0 s |
| planted: file syncs do nothing | 1896 / 2000 | | 0 | 1.4 s |
| planted: directory syncs do nothing | 1137 / 2000 | | 509 | 5.1 s |
| planted: torn tail not truncated | 779 / 2000 | | 655 | 9.4 s |

Failure reasons: skip-sync, 933 "acknowledged point missing", 284 "older than the acknowledged
value", 679 "recovery failed to open"; skip-dir-sync, 919 missing and 218 older; skip-truncate,
779 "write after recovery lost on reopen".

**Reading.**
- No acknowledged write was lost with power cuts landing anywhere in a flush.
- With file syncs skipped, a segment can come back torn; the engine then refuses to open
  (679 trials) instead of serving a damaged file. That is the intended behaviour: a segment is
  only renamed into place after it is synced, so a damaged one means the disk broke a promise.
- Skipping directory syncs now fails more often (1,137 against 965 without flushes): renames of
  segments and the creation of new WALs depend on them too.

## 2026-11-24: crash trials across compaction

- **Commands.** `build/crashtest --trials 2000 --seed 100000` (and with each `--plant`), then
  `build/crashtest --trials 10000 --seed 1`.
- **Change.** Flushing trials also compact once they have more than 2 to 4 segments, and the
  workload calls `tsdb_compact` directly in 0.2% of steps. Recovery now counts what it cleaned
  up, which shows where the power cuts landed.

| build | trials failed | acknowledged points checked | time |
|---|---|---|---|
| engine as written, 2,000 trials | **0 / 2000** | 1,041,117 | 7.4 s |
| planted: file syncs do nothing | 1891 / 2000 | | 1.4 s |
| planted: directory syncs do nothing | 1142 / 2000 | | 5.4 s |
| planted: torn tail not truncated | 766 / 2000 | | 9.2 s |
| engine as written, 10,000 trials (seed 1) | **0 / 10000** | 5,207,701 | about 40 s |

**Where the 10,000 power cuts landed** (from what recovery found):

| recovery found | trials |
|---|---|
| a torn WAL tail, cut off | 3,751 |
| segments | 3,510 |
| a compacted (merged) segment | 1,563 |
| a half-written segment file (cut mid-flush or mid-compaction) | 554 |
| old segments left behind by a compaction (cut while deleting them) | 105 |

**Reading.** No acknowledged write was lost in 10,000 power cuts, including 554 cuts in the
middle of writing a segment and 105 between a compaction's merged segment becoming durable and
its inputs being deleted. The planted bugs are still caught at the same rates as before.

## 2026-11-24: fuzzing the WAL and segment parsers

- **Commands.** `make build/san/fuzz_segment build/san/fuzz_wal`, then
  `build/san/fuzz_segment --runs N --seed S` and `build/san/fuzz_wal --runs N --seed S`.
  AddressSanitizer and UndefinedBehaviorSanitizer on. The local driver mutates valid seed files
  (it is not coverage-guided); CI also runs libFuzzer for 2 minutes per target.
- **What the targets do.** `fuzz_wal`: arbitrary bytes as the WAL of a database, then open,
  query, write enough to force a flush, close. `fuzz_segment`: arbitrary bytes as a segment
  file, then open and decode every block.

**How deep inputs got, segment target** (200,000 inputs each row unless noted):

| driver setting | segments opened | blocks decoded |
|---|---|---|
| checksums verified (normal build) | 42 of 20,000 (0.2%) | 40 |
| checksums skipped in fuzz builds | 405 (0.2%) | 495 |
| plus half the mutants edit bytes only in place | 2,354 (1.2%) | 1,972 |
| plus each target mutating only its own seed (the pool had mixed WAL and segment seeds) | 2,034 (1.0%) | 1,695 |
| plus only mutants that opened are kept to mutate further | 67,276 (33.6%) | 6,990 |

**Findings.**
- With checksums skipped, the WAL target found an out-of-bounds read within 5,000 inputs: a
  series record with id 0 read `series[-1]` (docs/LOG.md; fixed before this commit, regression
  test `test_wal_bad_records`).
- The driver's own first versions had a double free (a zero-byte `realloc` frees the block and
  returns NULL in glibc) and leaks, caught by the sanitizers; fixed in the driver.

**Final local runs, after the fix: no crashes.**

| target | seed | inputs | opened | blocks decoded / points recovered | time |
|---|---|---|---|---|---|
| segment | 2 | 3,000,000 | 1,028,204 | 73,383 blocks | 19.4 s |
| segment | 3 | 3,000,000 | 1,023,717 | 68,229 blocks | 18.7 s |
| WAL | 2 | 400,000 | 342,920 | 1,658,279 points | 95.7 s |

**Reading.** Checksums are good at their job, which is exactly why fuzzing must switch them off:
with them on, 99.8% of inputs stopped at the first check and the parsers behind it went
untested. The libFuzzer runs in CI are the stronger test; these local runs are what this laptop
can do with gcc alone.

## 2026-11-24: benchmarks against SQLite

- **Commands.** `make bench && build/bench && build/bench_sqlite`, run twice each (both runs
  shown where they differ).
- **Machine.** This laptop: NVMe SSD (WD PC SN740, 512 GB), ext4, gcc 13 with -O2. Data in the
  project folder (`experiments/out/`), never in a RAM-backed directory, so syncs are real.
- **Workload.** 10 series, 200,000 points each (2 million in all), one point per second, values
  a random walk in 0.1 steps, written round-robin. Same generator and seed in both programs.
- **SQLite setup.** 3.45.1, `points(series, ts, value, PRIMARY KEY(series, ts)) WITHOUT ROWID`,
  `journal_mode=WAL`, `synchronous=FULL` (each commit durable, the same promise as `tsdb_sync`),
  `INSERT OR REPLACE` (last write wins, as in tsdb).

| measure | tsdb-crashsafe | SQLite |
|---|---|---|
| ingest, durable every 1,000 points | **1.00 to 1.09 M points/s** | 0.61 M points/s |
| ingest, durable only at the end | **2.81 M points/s** | 1.49 to 1.50 M points/s (sync off) |
| ingest, durable after every point (2,000 points) | 2,099 to 2,125 points/s | **2,831 to 2,845 points/s** |
| storage on disk | **0.90 bytes per point** (compacted segment) | 23.24 bytes per point |
| one hour of one series (3,600 points), median | **170 us** | 252 to 261 us |
| same, 99th percentile | **197 to 212 us** | 317 to 601 us |
| full scan of one series (200,000 points) | **9.0 to 9.2 ms** | 14.5 to 16.0 ms |
| reopen after a crash, 64 MB WAL (2.2 M points) | 226 to 228 ms | not measured |

Recovery against WAL size (tsdb): 1 MB in 3 to 4 ms, 16 MB in 53 to 55 ms, 64 MB in 226 to
228 ms. Target was under 1 s for 64 MB: met.

The WAL costs 29 bytes per point (8-byte header, type byte, 20-byte payload); compaction to
segments brings that to 0.90 (about 1 bit per timestamp and 6.4 bits per value for this data).

**History of these numbers.** The first runs (commit "feat(bench)") had recovery at 2,988 ms
for 64 MB and a full scan at 25.1 ms, slower than SQLite's 14.8 ms. Both were fixed by the two
perf commits (chunked WAL replay; merging sorted sources instead of sorting), see docs/LOG.md.

**Where SQLite wins, and why.** Durable single-point writes are about 25% slower in tsdb.
A probe with raw system calls (2,000 x a 29-byte write then `fdatasync`, three runs) gave
1,972 to 2,135 per second on a growing file and 4,189 to 4,585 on a preallocated one: each
sync of a file that grows also has to commit its new size to the ext4 journal. tsdb's 2,100
sits right at the growing-file limit. Preallocating the WAL would fix it, but writes would then
overwrite preallocated space instead of appending, and faultfs models such changes as all-or-
nothing, so torn writes there would go untested. Left as future work: the crash guarantee
matters more here than single-write speed, and batching (one sync per batch) is 500 times faster
anyway.

## 2026-11-24: final crash run on fresh seeds

- **Command.** `make && build/crashtest --trials 10000 --seed 5000000`.
- **Engine.** As of "perf(query)" and later: chunked WAL replay and merged queries included.
  (Later commits change only the daemon and documents, not the storage engine.) Seeds 5,000,000
  to 5,009,999 were never used for any earlier run or decision.

| measure | result |
|---|---|
| trials failed | **0 / 10,000** |
| acknowledged points checked | 5,116,153 |
| trials with a torn WAL tail cut off | 3,705 |
| trials recovered with segments | 3,546 |
| trials with a compacted segment | 1,592 |
| power cut mid-flush or mid-compaction (half-written file left) | 555 |
| power cut while a compaction deleted its inputs | 99 |
| wall time | 24.6 s |

**Across the storage engine's history:** every crash run in this file passed (2,000 trials
WAL-only, 2,000 with flushes, 2,000 and 10,000 with compaction, 2,000 after the query rewrite,
and these 10,000), and every planted durability bug was caught.
