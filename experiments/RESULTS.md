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
